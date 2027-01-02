#pragma once
/// @file
/// Core data types, limits, asset records, scene entities, tile grids, and component reflection
/// descriptors for the Donner Engine editor.

#include <array>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <map>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/base/Utils.h"
#include "donner/base/json/JsonValue.h"
#include "donner/engine/core/Transforms.h"
#include "donner/engine/core/World.h"

namespace donner::engine {

/// Machine-readable error categories returned by editor operations.
enum class EditorErrorCode : uint8_t {
  InvalidArgument,
  NotFound,
  AlreadyExists,
  LimitExceeded,
  ParseError,
  IoError,
  PathEscape,
  CycleDetected,
  InvalidState,
};

/// Stream formatter for \ref EditorErrorCode.
inline std::ostream& operator<<(std::ostream& os, EditorErrorCode code) {
  switch (code) {
    case EditorErrorCode::InvalidArgument: return os << "InvalidArgument";
    case EditorErrorCode::NotFound: return os << "NotFound";
    case EditorErrorCode::AlreadyExists: return os << "AlreadyExists";
    case EditorErrorCode::LimitExceeded: return os << "LimitExceeded";
    case EditorErrorCode::ParseError: return os << "ParseError";
    case EditorErrorCode::IoError: return os << "IoError";
    case EditorErrorCode::PathEscape: return os << "PathEscape";
    case EditorErrorCode::CycleDetected: return os << "CycleDetected";
    case EditorErrorCode::InvalidState: return os << "InvalidState";
  }
  return os << "Unknown";
}

/// Error returned by fallible editor operations.
struct EditorError {
  EditorErrorCode code = EditorErrorCode::InvalidArgument;  //!< Category of failure.
  std::string message;                                      //!< Human-readable diagnostic.

  /// Equality operator.
  bool operator==(const EditorError&) const = default;

  /// Stream formatter for test diagnostics.
  friend std::ostream& operator<<(std::ostream& os, const EditorError& error) {
    return os << error.code << ": " << error.message;
  }
};

/// Result alias for fallible editor calls returning a value.
template <typename T>
using EditorResult = Expected<T, EditorError>;

/// Result alias for fallible editor calls returning no value.
using EditorStatus = Expected<void, EditorError>;

/// Categories of assets managed inside an editor project.
enum class EditorAssetType : uint8_t {
  Svg,
  Gltf,
  Audio,
  Rig,
  Particles,
  Scene,
  Prefab,
  TileSet,
};

/// Canonical lowercase name of an \ref EditorAssetType.
inline std::string_view EditorAssetTypeName(EditorAssetType type) {
  switch (type) {
    case EditorAssetType::Svg: return "svg";
    case EditorAssetType::Gltf: return "gltf";
    case EditorAssetType::Audio: return "audio";
    case EditorAssetType::Rig: return "rig";
    case EditorAssetType::Particles: return "particles";
    case EditorAssetType::Scene: return "scene";
    case EditorAssetType::Prefab: return "prefab";
    case EditorAssetType::TileSet: return "tileset";
  }
  return "svg";
}

/// Stream formatter for \ref EditorAssetType.
inline std::ostream& operator<<(std::ostream& os, EditorAssetType type) {
  return os << EditorAssetTypeName(type);
}

/// Parses a canonical lowercase asset type string.
inline std::optional<EditorAssetType> ParseEditorAssetType(std::string_view name) {
  if (name == "svg") {
    return EditorAssetType::Svg;
  }
  if (name == "gltf") {
    return EditorAssetType::Gltf;
  }
  if (name == "audio") {
    return EditorAssetType::Audio;
  }
  if (name == "rig") {
    return EditorAssetType::Rig;
  }
  if (name == "particles") {
    return EditorAssetType::Particles;
  }
  if (name == "scene") {
    return EditorAssetType::Scene;
  }
  if (name == "prefab") {
    return EditorAssetType::Prefab;
  }
  if (name == "tileset") {
    return EditorAssetType::TileSet;
  }
  return std::nullopt;
}

/// Infers an asset type from a relative filename's extension(s).
inline std::optional<EditorAssetType> InferEditorAssetType(std::string_view relativePath) {
  const auto endsWith = [&](std::string_view suffix) {
    if (relativePath.size() < suffix.size()) {
      return false;
    }
    const std::string_view tail = relativePath.substr(relativePath.size() - suffix.size());
    for (size_t i = 0; i < suffix.size(); ++i) {
      const char a = tail[i] >= 'A' && tail[i] <= 'Z' ? static_cast<char>(tail[i] + 32) : tail[i];
      if (a != suffix[i]) {
        return false;
      }
    }
    return true;
  };
  if (endsWith(".scene.json") || endsWith(".scene.svg")) {
    return EditorAssetType::Scene;
  }
  if (endsWith(".prefab.json") || endsWith(".prefab.svg")) {
    return EditorAssetType::Prefab;
  }
  if (endsWith(".tileset.json")) {
    return EditorAssetType::TileSet;
  }
  if (endsWith(".rig.json")) {
    return EditorAssetType::Rig;
  }
  if (endsWith(".particles.json")) {
    return EditorAssetType::Particles;
  }
  if (endsWith(".svg")) {
    return EditorAssetType::Svg;
  }
  if (endsWith(".gltf") || endsWith(".glb")) {
    return EditorAssetType::Gltf;
  }
  if (endsWith(".wav") || endsWith(".ogg") || endsWith(".mp3") || endsWith(".flac")) {
    return EditorAssetType::Audio;
  }
  return std::nullopt;
}

/// Stable 64-bit asset identifier persisted in `<asset>.meta.json`. Zero is invalid.
struct EditorAssetId {
  uint64_t value = 0;  //!< Numeric identifier.

  /// True for a non-zero ID.
  bool isValid() const { return value != 0; }

  /// Canonical 16-character lowercase hexadecimal string.
  std::string toHex() const {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0') << std::setw(16) << value;
    return oss.str();
  }

  /// Parses a 16-character hexadecimal string, refusing zero or malformed input.
  static std::optional<EditorAssetId> FromHex(std::string_view hex) {
    if (hex.size() != 16u) {
      return std::nullopt;
    }
    uint64_t parsed = 0;
    for (char c : hex) {
      parsed <<= 4u;
      if (c >= '0' && c <= '9') {
        parsed |= static_cast<uint64_t>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        parsed |= static_cast<uint64_t>(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        parsed |= static_cast<uint64_t>(c - 'A' + 10);
      } else {
        return std::nullopt;
      }
    }
    if (parsed == 0) {
      return std::nullopt;
    }
    return EditorAssetId{parsed};
  }

  /// Ordering operator.
  auto operator<=>(const EditorAssetId&) const = default;
  /// Equality operator.
  bool operator==(const EditorAssetId&) const = default;

  /// Stream formatter.
  friend std::ostream& operator<<(std::ostream& os, const EditorAssetId& id) {
    return os << id.toHex();
  }
};

/// Metadata tracked for one asset inside a project directory.
struct EditorAssetRecord {
  EditorAssetId id;                             //!< Stable asset ID.
  EditorAssetType type = EditorAssetType::Svg;  //!< Asset category.
  std::string relativePath;                     //!< Forward-slash path under project root.
  uint64_t sizeBytes = 0;                       //!< File size in bytes.
  uint64_t contentHash = 0;                     //!< 64-bit FNV-1a content hash.
  json::JsonValue importSettings;               //!< Preserved sidecar import settings.

  /// Equality operator.
  bool operator==(const EditorAssetRecord&) const = default;
};

/// Sorted property map for one component attached to an entity.
using EditorPropertyMap = std::map<std::string, json::JsonValue>;

/// One property or component override applied on top of a prefab instance.
struct EditorPrefabOverride {
  std::string target;     //!< Relative target path inside prefab (empty for prefab root).
  std::string component;  //!< Component name, or `"@name"`, `"@transform2d"`, `"@transform3d"`.
  std::string property;   //!< Property key within component.
  json::JsonValue value;  //!< Replacement value when \ref remove is false.
  bool remove = false;    //!< True to delete \ref property or whole component.

  /// Equality operator.
  bool operator==(const EditorPrefabOverride&) const = default;
};

/// Prefab reference stored on an instantiated entity.
struct EditorPrefabRef {
  std::string source;                           //!< Project-relative path or ID of the prefab.
  std::vector<EditorPrefabOverride> overrides;  //!< Per-instance overrides.

  /// Equality operator.
  bool operator==(const EditorPrefabRef&) const = default;
};

/// Integer coordinate of one cell in a 3D tile grid.
struct TileCoord {
  int32_t x = 0;  //!< Grid column along X.
  int32_t y = 0;  //!< Height level along Y.
  int32_t z = 0;  //!< Depth slice along Z.

  /// Ordering operator.
  auto operator<=>(const TileCoord&) const = default;
  /// Equality operator.
  bool operator==(const TileCoord&) const = default;

  /// Stream formatter.
  friend std::ostream& operator<<(std::ostream& os, const TileCoord& c) {
    return os << "(" << c.x << ", " << c.y << ", " << c.z << ")";
  }
};

/// One placed tile in a \ref TileGrid.
struct TileCell {
  std::string tileId;         //!< Tile identifier inside the referenced tile set.
  uint8_t rotationSteps = 0;  //!< 90-degree clockwise Y-axis rotation steps, masked to `[0, 3]`.

  /// Equality operator.
  bool operator==(const TileCell&) const = default;
};

/// Sparse 3D grid of tiles authored inside a scene.
struct TileGrid {
  double cellSize = 1.0;                //!< World-space size of one grid cell.
  std::string tileSetAsset;             //!< Relative path to the active `.tileset.json` asset.
  int32_t playPlaneZ = 0;               //!< Z slice defining the 2D gameplay collision plane.
  std::map<TileCoord, TileCell> cells;  //!< Placed tiles keyed by integer grid coordinate.

  /// Equality operator.
  bool operator==(const TileGrid&) const = default;
};

/// Collision outline profile of a tile in the XY play plane.
enum class TileCollisionShape : uint8_t {
  None,
  SolidBox,
  RampUpRight,
  RampUpLeft,
  PlatformTop,
};

/// Canonical string name for \ref TileCollisionShape.
inline std::string_view TileCollisionShapeName(TileCollisionShape shape) {
  switch (shape) {
    case TileCollisionShape::None: return "none";
    case TileCollisionShape::SolidBox: return "solid_box";
    case TileCollisionShape::RampUpRight: return "ramp_up_right";
    case TileCollisionShape::RampUpLeft: return "ramp_up_left";
    case TileCollisionShape::PlatformTop: return "platform_top";
  }
  return "none";
}

/// Parses a \ref TileCollisionShape string.
inline std::optional<TileCollisionShape> ParseTileCollisionShape(std::string_view name) {
  if (name == "none") {
    return TileCollisionShape::None;
  }
  if (name == "solid_box") {
    return TileCollisionShape::SolidBox;
  }
  if (name == "ramp_up_right") {
    return TileCollisionShape::RampUpRight;
  }
  if (name == "ramp_up_left") {
    return TileCollisionShape::RampUpLeft;
  }
  if (name == "platform_top") {
    return TileCollisionShape::PlatformTop;
  }
  return std::nullopt;
}

/// Stream formatter for \ref TileCollisionShape.
inline std::ostream& operator<<(std::ostream& os, TileCollisionShape shape) {
  return os << TileCollisionShapeName(shape);
}

/// One entry in a tile set palette (backed by a built-in primitive or a glTF asset).
struct TilePaletteEntry {
  std::string id;           //!< Unique tile identifier.
  std::string label;        //!< Human-readable palette display name.
  std::string builtinMesh;  //!< Built-in mesh name (`cube`, `ramp`, `slab`, `pillar`).
  std::string meshAsset;    //!< Optional project-relative glTF/GLB mesh asset path.
  std::array<float, 4> color = {0.72f, 0.78f, 0.85f, 1.0f};     //!< RGBA preview tint.
  TileCollisionShape collision = TileCollisionShape::SolidBox;  //!< Play-plane collision shape.
  double height = 1.0;  //!< Nominal tile height in cell units.

  /// Equality operator.
  bool operator==(const TilePaletteEntry&) const = default;
};

/// Tile set definition loaded from a `.tileset.json` asset or constructed procedurally.
struct TileSetAsset {
  std::string name;                     //!< Display name of the tile set.
  double cellSize = 1.0;                //!< Default grid cell size in world units.
  std::vector<TilePaletteEntry> tiles;  //!< Palette entries.

  /// Finds a tile definition by ID.
  const TilePaletteEntry* find(std::string_view tileId) const UTILS_LIFETIME_BOUND {
    for (const TilePaletteEntry& entry : tiles) {
      if (entry.id == tileId) {
        return &entry;
      }
    }
    return nullptr;
  }

  /// Equality operator.
  bool operator==(const TileSetAsset&) const = default;
};

/// One authored entity in an \ref EditorScene.
struct EditorSceneEntity {
  StableId id;                                          //!< Unique non-zero stable ID.
  std::string name;                                     //!< Entity display name.
  std::optional<StableId> parent;                       //!< Optional parent entity ID.
  std::optional<Transform2D> transform2d;               //!< Optional local 2D transform.
  std::optional<Transform3D> transform3d;               //!< Optional local 3D transform.
  std::map<std::string, EditorPropertyMap> components;  //!< Components keyed by type name.
  std::optional<EditorPrefabRef> prefab;                //!< Optional prefab instance data.

  /// Equality operator.
  bool operator==(const EditorSceneEntity&) const = default;
};

/// Resource caps enforced while loading, validating, or saving scenes and tile sets.
struct EditorSceneLimits {
  size_t maxBytes = 16u * 1024u * 1024u;    //!< Maximum input JSON size in bytes.
  size_t maxEntities = 65536u;              //!< Maximum entities in one scene.
  size_t maxDepth = 128u;                   //!< Maximum parent chain depth.
  size_t maxComponentsPerEntity = 64u;      //!< Maximum components on one entity.
  size_t maxPropertiesPerComponent = 128u;  //!< Maximum properties per component.
  size_t maxPrefabOverrides = 256u;         //!< Maximum overrides on one prefab instance.
  size_t maxTiles = 65536u;                 //!< Maximum painted tile cells in one scene.
  size_t maxPaletteTiles = 1024u;           //!< Maximum tile definitions in one tile set.
  size_t maxNameLength = 256u;              //!< Maximum string length for names and keys.
};

/// Authored editor scene: entity hierarchy, transforms, components, prefabs, and tile grid.
struct EditorScene {
  /// Schema version written to JSON files.
  static constexpr uint32_t kSchemaVersion = 1;

  uint32_t version = kSchemaVersion;        //!< Scene schema version.
  std::string name;                         //!< Scene display name.
  std::vector<EditorSceneEntity> entities;  //!< Entities in authoring order.
  TileGrid tileGrid;                        //!< 3D tile grid for stage authoring.

  /// Finds a mutable entity by stable ID.
  EditorSceneEntity* find(StableId id) UTILS_LIFETIME_BOUND {
    for (EditorSceneEntity& entity : entities) {
      if (entity.id == id) {
        return &entity;
      }
    }
    return nullptr;
  }

  /// Finds a const entity by stable ID.
  const EditorSceneEntity* find(StableId id) const UTILS_LIFETIME_BOUND {
    for (const EditorSceneEntity& entity : entities) {
      if (entity.id == id) {
        return &entity;
      }
    }
    return nullptr;
  }

  /// Finds the first entity with \p entityName.
  const EditorSceneEntity* findByName(std::string_view entityName) const UTILS_LIFETIME_BOUND {
    for (const EditorSceneEntity& entity : entities) {
      if (entity.name == entityName) {
        return &entity;
      }
    }
    return nullptr;
  }

  /// Returns direct children of \p parent (or root entities when \p parent is empty).
  std::vector<StableId> childrenOf(std::optional<StableId> parent) const {
    std::vector<StableId> result;
    for (const EditorSceneEntity& entity : entities) {
      if (entity.parent == parent) {
        result.push_back(entity.id);
      }
    }
    return result;
  }

  /// Returns the next unused stable ID (one greater than the highest existing ID).
  StableId nextStableId() const {
    uint64_t highest = 0;
    for (const EditorSceneEntity& entity : entities) {
      if (entity.id.value > highest) {
        highest = entity.id.value;
      }
    }
    return StableId{highest + 1u};
  }

  /// Equality operator.
  bool operator==(const EditorScene&) const = default;
};

/// Severity of an entry in the editor console.
enum class ConsoleSeverity : uint8_t {
  Info,
  Warning,
  Error,
};

/// Stream formatter for \ref ConsoleSeverity.
inline std::ostream& operator<<(std::ostream& os, ConsoleSeverity severity) {
  switch (severity) {
    case ConsoleSeverity::Info: return os << "Info";
    case ConsoleSeverity::Warning: return os << "Warning";
    case ConsoleSeverity::Error: return os << "Error";
  }
  return os << "Unknown";
}

/// One message recorded in the editor console log.
struct ConsoleEntry {
  uint64_t sequence = 0;                             //!< Monotonic log sequence number.
  ConsoleSeverity severity = ConsoleSeverity::Info;  //!< Severity level.
  std::string category;                              //!< Originating subsystem name.
  std::string message;                               //!< Message body.

  /// Equality operator.
  bool operator==(const ConsoleEntry&) const = default;
};

/// Widget/data kind for one field of a reflected component in the Inspector.
enum class ComponentFieldKind : uint8_t {
  Bool,
  Int,
  Float,
  Vec2,
  Vec3,
  Color4,
  String,
  Enum,
  AssetRef,
};

/// Stream formatter for \ref ComponentFieldKind.
inline std::ostream& operator<<(std::ostream& os, ComponentFieldKind kind) {
  switch (kind) {
    case ComponentFieldKind::Bool: return os << "Bool";
    case ComponentFieldKind::Int: return os << "Int";
    case ComponentFieldKind::Float: return os << "Float";
    case ComponentFieldKind::Vec2: return os << "Vec2";
    case ComponentFieldKind::Vec3: return os << "Vec3";
    case ComponentFieldKind::Color4: return os << "Color4";
    case ComponentFieldKind::String: return os << "String";
    case ComponentFieldKind::Enum: return os << "Enum";
    case ComponentFieldKind::AssetRef: return os << "AssetRef";
  }
  return os << "Unknown";
}

/// Metadata describing one editable property of a component for the Inspector UI.
struct ComponentFieldDesc {
  std::string name;                                     //!< Property key in \ref EditorPropertyMap.
  std::string label;                                    //!< Human-readable inspector label.
  ComponentFieldKind kind = ComponentFieldKind::Float;  //!< Field data and widget kind.
  std::string unit;                            //!< Optional unit suffix (`m`, `deg`, `m/s`).
  double minValue = 0.0;                       //!< Optional minimum value when \ref hasRange.
  double maxValue = 0.0;                       //!< Optional maximum value when \ref hasRange.
  bool hasRange = false;                       //!< True to clamp and show slider/range.
  double step = 0.1;                           //!< Drag speed / increment step.
  std::vector<std::string> enumOptions;        //!< Allowed option names for \ref Enum.
  std::optional<EditorAssetType> assetFilter;  //!< Optional asset type filter for \ref AssetRef.
  json::JsonValue defaultValue;                //!< Default value when adding the component.
};

/// Description of one component type that games register for automatic Inspector editing.
struct ComponentDesc {
  std::string typeName;                    //!< Component key stored in `SceneEntity::components`.
  std::string displayName;                 //!< Header label shown in the Inspector.
  std::string category = "General";        //!< Grouping label in the Add Component menu.
  std::vector<ComponentFieldDesc> fields;  //!< Ordered editable fields.

  /// Builds a default \ref EditorPropertyMap from each field's \ref
  /// ComponentFieldDesc::defaultValue.
  EditorPropertyMap makeDefaultProperties() const {
    EditorPropertyMap props;
    for (const ComponentFieldDesc& field : fields) {
      props[field.name] = field.defaultValue;
    }
    return props;
  }
};

/**
 * Registry of component schemas used by the Inspector so games can register their own components
 * with names, ranges, and units and receive Inspector controls without writing new UI code.
 */
class ComponentRegistry {
public:
  /// Maximum component types registered in one editor instance.
  static constexpr size_t kMaxComponents = 512u;

  /// Registers or replaces a component description. Refuses empty type names or excess count.
  EditorStatus registerComponent(ComponentDesc desc) {
    if (desc.typeName.empty()) {
      return Unexpected(
          EditorError{EditorErrorCode::InvalidArgument, "Component typeName must not be empty"});
    }
    for (ComponentDesc& existing : descriptors_) {
      if (existing.typeName == desc.typeName) {
        existing = std::move(desc);
        return {};
      }
    }
    if (descriptors_.size() >= kMaxComponents) {
      return Unexpected(
          EditorError{EditorErrorCode::LimitExceeded, "ComponentRegistry limit exceeded"});
    }
    if (desc.displayName.empty()) {
      desc.displayName = desc.typeName;
    }
    descriptors_.push_back(std::move(desc));
    return {};
  }

  /// Looks up a component description by \p typeName.
  const ComponentDesc* find(std::string_view typeName) const UTILS_LIFETIME_BOUND {
    for (const ComponentDesc& desc : descriptors_) {
      if (desc.typeName == typeName) {
        return &desc;
      }
    }
    return nullptr;
  }

  /// Returns all registered component descriptions in registration order.
  const std::vector<ComponentDesc>& all() const UTILS_LIFETIME_BOUND { return descriptors_; }

  /// Registers standard engine components (`AssetInstance`, `SvgSprite`, `MeshRenderer`,
  /// `Collider2D`, `RigidBody2D`).
  void registerBuiltins() {
    (void)registerComponent(ComponentDesc{
        .typeName = "AssetInstance",
        .displayName = "Asset Instance",
        .category = "Assets",
        .fields =
            {
                ComponentFieldDesc{
                    .name = "assetPath",
                    .label = "Asset Path",
                    .kind = ComponentFieldKind::AssetRef,
                    .defaultValue = json::JsonValue(std::string("")),
                },
                ComponentFieldDesc{
                    .name = "assetType",
                    .label = "Asset Type",
                    .kind = ComponentFieldKind::Enum,
                    .enumOptions = {"svg", "gltf", "prefab", "audio", "rig", "particles",
                                    "tileset"},
                    .defaultValue = json::JsonValue(std::string("svg")),
                },
            },
    });
    (void)registerComponent(ComponentDesc{
        .typeName = "SvgSprite",
        .displayName = "SVG Sprite",
        .category = "Rendering",
        .fields =
            {
                ComponentFieldDesc{
                    .name = "asset",
                    .label = "SVG Asset",
                    .kind = ComponentFieldKind::AssetRef,
                    .assetFilter = EditorAssetType::Svg,
                    .defaultValue = json::JsonValue(std::string("")),
                },
                ComponentFieldDesc{
                    .name = "width",
                    .label = "Width",
                    .kind = ComponentFieldKind::Float,
                    .unit = "m",
                    .minValue = 0.05,
                    .maxValue = 50.0,
                    .hasRange = true,
                    .step = 0.1,
                    .defaultValue = json::JsonValue(1.5),
                },
                ComponentFieldDesc{
                    .name = "height",
                    .label = "Height",
                    .kind = ComponentFieldKind::Float,
                    .unit = "m",
                    .minValue = 0.05,
                    .maxValue = 50.0,
                    .hasRange = true,
                    .step = 0.1,
                    .defaultValue = json::JsonValue(2.0),
                },
                ComponentFieldDesc{
                    .name = "faceCamera",
                    .label = "Face Camera",
                    .kind = ComponentFieldKind::Bool,
                    .defaultValue = json::JsonValue(true),
                },
            },
    });
    (void)registerComponent(ComponentDesc{
        .typeName = "MeshRenderer",
        .displayName = "Mesh Renderer",
        .category = "Rendering",
        .fields =
            {
                ComponentFieldDesc{
                    .name = "meshAsset",
                    .label = "Mesh Asset",
                    .kind = ComponentFieldKind::AssetRef,
                    .assetFilter = EditorAssetType::Gltf,
                    .defaultValue = json::JsonValue(std::string("")),
                },
                ComponentFieldDesc{
                    .name = "color",
                    .label = "Tint",
                    .kind = ComponentFieldKind::Color4,
                    .defaultValue = json::JsonValue(
                        json::JsonValue::Array{json::JsonValue(0.85), json::JsonValue(0.88),
                                               json::JsonValue(0.92), json::JsonValue(1.0)}),
                },
                ComponentFieldDesc{
                    .name = "castShadow",
                    .label = "Cast Shadow",
                    .kind = ComponentFieldKind::Bool,
                    .defaultValue = json::JsonValue(true),
                },
            },
    });
    (void)registerComponent(ComponentDesc{
        .typeName = "Collider2D",
        .displayName = "Collider 2D",
        .category = "Physics",
        .fields =
            {
                ComponentFieldDesc{
                    .name = "shape",
                    .label = "Shape",
                    .kind = ComponentFieldKind::Enum,
                    .enumOptions = {"box", "circle", "capsule"},
                    .defaultValue = json::JsonValue(std::string("box")),
                },
                ComponentFieldDesc{
                    .name = "size",
                    .label = "Size",
                    .kind = ComponentFieldKind::Vec2,
                    .unit = "m",
                    .minValue = 0.05,
                    .maxValue = 100.0,
                    .hasRange = true,
                    .step = 0.05,
                    .defaultValue = json::JsonValue(
                        json::JsonValue::Array{json::JsonValue(1.0), json::JsonValue(1.0)}),
                },
                ComponentFieldDesc{
                    .name = "isTrigger",
                    .label = "Trigger",
                    .kind = ComponentFieldKind::Bool,
                    .defaultValue = json::JsonValue(false),
                },
            },
    });
    (void)registerComponent(ComponentDesc{
        .typeName = "RigidBody2D",
        .displayName = "Rigid Body 2D",
        .category = "Physics",
        .fields =
            {
                ComponentFieldDesc{
                    .name = "bodyType",
                    .label = "Body Type",
                    .kind = ComponentFieldKind::Enum,
                    .enumOptions = {"static", "kinematic", "dynamic"},
                    .defaultValue = json::JsonValue(std::string("dynamic")),
                },
                ComponentFieldDesc{
                    .name = "mass",
                    .label = "Mass",
                    .kind = ComponentFieldKind::Float,
                    .unit = "kg",
                    .minValue = 0.01,
                    .maxValue = 1000.0,
                    .hasRange = true,
                    .step = 0.1,
                    .defaultValue = json::JsonValue(1.0),
                },
                ComponentFieldDesc{
                    .name = "gravityScale",
                    .label = "Gravity Scale",
                    .kind = ComponentFieldKind::Float,
                    .minValue = -4.0,
                    .maxValue = 4.0,
                    .hasRange = true,
                    .step = 0.05,
                    .defaultValue = json::JsonValue(1.0),
                },
            },
    });
  }

private:
  std::vector<ComponentDesc> descriptors_;
};

}  // namespace donner::engine
