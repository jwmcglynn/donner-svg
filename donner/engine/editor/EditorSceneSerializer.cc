#include "donner/engine/editor/EditorSceneSerializer.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>

#include "donner/base/json/JsonParser.h"
#include "donner/base/json/JsonSerializer.h"

namespace donner::engine {

namespace {

bool IsFinite(double v) {
  return std::isfinite(v);
}

bool IsFiniteVec2(const Vector2d& v) {
  return IsFinite(v.x) && IsFinite(v.y);
}

bool IsFiniteVec3(const Vector3d& v) {
  return IsFinite(v.x) && IsFinite(v.y) && IsFinite(v.z);
}

bool IsFiniteQuat(const Quaterniond& q) {
  return IsFinite(q.x) && IsFinite(q.y) && IsFinite(q.z) && IsFinite(q.w);
}

json::JsonValue MakeVec2Json(const Vector2d& v) {
  json::JsonValue::Array arr;
  arr.emplace_back(v.x);
  arr.emplace_back(v.y);
  return json::JsonValue(std::move(arr));
}

json::JsonValue MakeVec3Json(const Vector3d& v) {
  json::JsonValue::Array arr;
  arr.emplace_back(v.x);
  arr.emplace_back(v.y);
  arr.emplace_back(v.z);
  return json::JsonValue(std::move(arr));
}

json::JsonValue MakeQuatJson(const Quaterniond& q) {
  json::JsonValue::Array arr;
  arr.emplace_back(q.x);
  arr.emplace_back(q.y);
  arr.emplace_back(q.z);
  arr.emplace_back(q.w);
  return json::JsonValue(std::move(arr));
}

std::optional<Vector2d> ParseVec2Json(const json::JsonValue* value) {
  if (value == nullptr || !value->isArray() || value->asArray()->size() != 2u) {
    return std::nullopt;
  }
  const auto& arr = *value->asArray();
  const auto x = arr[0].toDouble();
  const auto y = arr[1].toDouble();
  if (!x || !y || !IsFinite(*x) || !IsFinite(*y)) {
    return std::nullopt;
  }
  return Vector2d(*x, *y);
}

std::optional<Vector3d> ParseVec3Json(const json::JsonValue* value) {
  if (value == nullptr || !value->isArray() || value->asArray()->size() != 3u) {
    return std::nullopt;
  }
  const auto& arr = *value->asArray();
  const auto x = arr[0].toDouble();
  const auto y = arr[1].toDouble();
  const auto z = arr[2].toDouble();
  if (!x || !y || !z || !IsFinite(*x) || !IsFinite(*y) || !IsFinite(*z)) {
    return std::nullopt;
  }
  return Vector3d{*x, *y, *z};
}

std::optional<Quaterniond> ParseQuatJson(const json::JsonValue* value) {
  if (value == nullptr || !value->isArray() || value->asArray()->size() != 4u) {
    return std::nullopt;
  }
  const auto& arr = *value->asArray();
  const auto x = arr[0].toDouble();
  const auto y = arr[1].toDouble();
  const auto z = arr[2].toDouble();
  const auto w = arr[3].toDouble();
  if (!x || !y || !z || !w || !IsFinite(*x) || !IsFinite(*y) || !IsFinite(*z) || !IsFinite(*w)) {
    return std::nullopt;
  }
  return Quaterniond{*x, *y, *z, *w};
}

json::JsonLimits BuildJsonLimits(const EditorSceneLimits& limits) {
  json::JsonLimits jsonLimits;
  jsonLimits.maxBytes = limits.maxBytes;
  jsonLimits.maxDepth = 32u;
  jsonLimits.duplicateKeys = json::DuplicateKeyPolicy::Reject;
  return jsonLimits;
}

}  // namespace

EditorStatus ValidateEditorScene(const EditorScene& scene, const EditorSceneLimits& limits) {
  if (scene.version != EditorScene::kSchemaVersion) {
    return Unexpected(EditorError{EditorErrorCode::ParseError, "Unsupported scene schema version"});
  }
  if (scene.name.size() > limits.maxNameLength) {
    return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Scene name exceeds limit"});
  }
  if (scene.entities.size() > limits.maxEntities) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Scene entity count exceeds limit"});
  }
  if (scene.tileGrid.cells.size() > limits.maxTiles) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Scene tile count exceeds limit"});
  }
  if (!IsFinite(scene.tileGrid.cellSize) || scene.tileGrid.cellSize <= 0.0) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidArgument, "Tile grid cellSize must be finite and > 0"});
  }

  std::unordered_map<uint64_t, size_t> indexById;
  indexById.reserve(scene.entities.size());
  for (size_t i = 0; i < scene.entities.size(); ++i) {
    const EditorSceneEntity& entity = scene.entities[i];
    if (!entity.id.isValid()) {
      return Unexpected(
          EditorError{EditorErrorCode::InvalidArgument, "Entity has invalid zero StableId"});
    }
    if (!indexById.emplace(entity.id.value, i).second) {
      return Unexpected(
          EditorError{EditorErrorCode::AlreadyExists,
                      "Duplicate entity StableId #" + std::to_string(entity.id.value)});
    }
    if (entity.name.size() > limits.maxNameLength) {
      return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Entity name exceeds limit"});
    }
    if (entity.transform2d.has_value()) {
      const Transform2D& t = *entity.transform2d;
      if (!IsFiniteVec2(t.position) || !IsFinite(t.rotationRadians) || !IsFiniteVec2(t.scale)) {
        return Unexpected(
            EditorError{EditorErrorCode::InvalidArgument, "Non-finite Transform2D component"});
      }
    }
    if (entity.transform3d.has_value()) {
      const Transform3D& t = *entity.transform3d;
      if (!IsFiniteVec3(t.position) || !IsFiniteQuat(t.rotation) || !IsFiniteVec3(t.scale)) {
        return Unexpected(
            EditorError{EditorErrorCode::InvalidArgument, "Non-finite Transform3D component"});
      }
    }
    if (entity.components.size() > limits.maxComponentsPerEntity) {
      return Unexpected(
          EditorError{EditorErrorCode::LimitExceeded, "Entity component count exceeds limit"});
    }
    for (const auto& [compName, props] : entity.components) {
      if (compName.empty() || compName.size() > limits.maxNameLength) {
        return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Invalid component name"});
      }
      if (props.size() > limits.maxPropertiesPerComponent) {
        return Unexpected(
            EditorError{EditorErrorCode::LimitExceeded, "Component property count exceeds limit"});
      }
      for (const auto& [propKey, propVal] : props) {
        (void)propVal;
        if (propKey.empty() || propKey.size() > limits.maxNameLength) {
          return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Invalid property name"});
        }
      }
    }
    if (entity.prefab.has_value()) {
      if (entity.prefab->source.empty() || entity.prefab->source.size() > limits.maxNameLength) {
        return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Invalid prefab source"});
      }
      if (entity.prefab->overrides.size() > limits.maxPrefabOverrides) {
        return Unexpected(
            EditorError{EditorErrorCode::LimitExceeded, "Prefab override count exceeds limit"});
      }
    }
  }

  for (const EditorSceneEntity& entity : scene.entities) {
    std::optional<StableId> cur = entity.parent;
    size_t depth = 0;
    while (cur.has_value()) {
      const auto it = indexById.find(cur->value);
      if (it == indexById.end()) {
        return Unexpected(
            EditorError{EditorErrorCode::NotFound,
                        "Entity references missing parent #" + std::to_string(cur->value)});
      }
      if (cur->value == entity.id.value) {
        return Unexpected(EditorError{EditorErrorCode::CycleDetected, "Parent cycle detected"});
      }
      ++depth;
      if (depth > limits.maxDepth) {
        return Unexpected(
            EditorError{EditorErrorCode::LimitExceeded, "Entity hierarchy depth exceeds limit"});
      }
      cur = scene.entities[it->second].parent;
    }
  }

  for (const auto& [coord, cell] : scene.tileGrid.cells) {
    (void)coord;
    if (cell.tileId.empty() || cell.tileId.size() > limits.maxNameLength) {
      return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Invalid tile ID in grid"});
    }
    if (cell.rotationSteps >= 4u) {
      return Unexpected(
          EditorError{EditorErrorCode::InvalidArgument, "Tile rotationSteps must be in [0, 3]"});
    }
  }

  return {};
}

EditorResult<std::string> SaveEditorSceneJson(const EditorScene& scene,
                                              const EditorSceneLimits& limits) {
  if (EditorStatus status = ValidateEditorScene(scene, limits); !status.has_value()) {
    return Unexpected(std::move(status).error());
  }

  json::JsonValue root = json::JsonValue::MakeObject();
  root.set("version", json::JsonValue(static_cast<uint64_t>(scene.version)));
  root.set("name", json::JsonValue(scene.name));

  json::JsonValue::Array entitiesArr;
  entitiesArr.reserve(scene.entities.size());
  for (const EditorSceneEntity& entity : scene.entities) {
    json::JsonValue entObj = json::JsonValue::MakeObject();
    entObj.set("id", json::JsonValue(entity.id.value));
    entObj.set("name", json::JsonValue(entity.name));
    if (entity.parent.has_value()) {
      entObj.set("parent", json::JsonValue(entity.parent->value));
    }
    if (entity.transform2d.has_value()) {
      json::JsonValue t2 = json::JsonValue::MakeObject();
      t2.set("position", MakeVec2Json(entity.transform2d->position));
      t2.set("rotationRadians", json::JsonValue(entity.transform2d->rotationRadians));
      t2.set("scale", MakeVec2Json(entity.transform2d->scale));
      entObj.set("transform2d", std::move(t2));
    }
    if (entity.transform3d.has_value()) {
      json::JsonValue t3 = json::JsonValue::MakeObject();
      t3.set("position", MakeVec3Json(entity.transform3d->position));
      t3.set("rotation", MakeQuatJson(entity.transform3d->rotation));
      t3.set("scale", MakeVec3Json(entity.transform3d->scale));
      entObj.set("transform3d", std::move(t3));
    }
    if (!entity.components.empty()) {
      json::JsonValue compsObj = json::JsonValue::MakeObject();
      for (const auto& [compName, props] : entity.components) {
        json::JsonValue propObj = json::JsonValue::MakeObject();
        for (const auto& [propKey, propVal] : props) {
          propObj.set(propKey, propVal);
        }
        compsObj.set(compName, std::move(propObj));
      }
      entObj.set("components", std::move(compsObj));
    }
    if (entity.prefab.has_value()) {
      json::JsonValue prefabObj = json::JsonValue::MakeObject();
      prefabObj.set("source", json::JsonValue(entity.prefab->source));
      json::JsonValue::Array ovArr;
      ovArr.reserve(entity.prefab->overrides.size());
      for (const EditorPrefabOverride& ov : entity.prefab->overrides) {
        json::JsonValue ovObj = json::JsonValue::MakeObject();
        ovObj.set("target", json::JsonValue(ov.target));
        ovObj.set("component", json::JsonValue(ov.component));
        ovObj.set("property", json::JsonValue(ov.property));
        ovObj.set("remove", json::JsonValue(ov.remove));
        if (!ov.remove) {
          ovObj.set("value", ov.value);
        }
        ovArr.push_back(std::move(ovObj));
      }
      prefabObj.set("overrides", json::JsonValue(std::move(ovArr)));
      entObj.set("prefab", std::move(prefabObj));
    }
    entitiesArr.push_back(std::move(entObj));
  }
  root.set("entities", json::JsonValue(std::move(entitiesArr)));

  json::JsonValue gridObj = json::JsonValue::MakeObject();
  gridObj.set("cellSize", json::JsonValue(scene.tileGrid.cellSize));
  gridObj.set("tileSetAsset", json::JsonValue(scene.tileGrid.tileSetAsset));
  gridObj.set("playPlaneZ", json::JsonValue(static_cast<int64_t>(scene.tileGrid.playPlaneZ)));
  json::JsonValue::Array tilesArr;
  tilesArr.reserve(scene.tileGrid.cells.size());
  for (const auto& [coord, cell] : scene.tileGrid.cells) {
    json::JsonValue cellObj = json::JsonValue::MakeObject();
    cellObj.set("x", json::JsonValue(static_cast<int64_t>(coord.x)));
    cellObj.set("y", json::JsonValue(static_cast<int64_t>(coord.y)));
    cellObj.set("z", json::JsonValue(static_cast<int64_t>(coord.z)));
    cellObj.set("tileId", json::JsonValue(cell.tileId));
    cellObj.set("rotationSteps", json::JsonValue(static_cast<uint64_t>(cell.rotationSteps)));
    tilesArr.push_back(std::move(cellObj));
  }
  gridObj.set("cells", json::JsonValue(std::move(tilesArr)));
  root.set("tileGrid", std::move(gridObj));

  json::JsonSerializeOptions options;
  options.indent = 2;
  options.sortObjectKeys = true;
  std::string serialized = json::SerializeJson(root, options);
  if (serialized.size() > limits.maxBytes) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Serialized scene exceeds maxBytes"});
  }
  return serialized;
}

EditorResult<EditorScene> LoadEditorSceneJson(std::string_view jsonSource,
                                              const EditorSceneLimits& limits) {
  if (jsonSource.size() > limits.maxBytes) {
    return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Scene JSON exceeds maxBytes"});
  }

  const json::JsonResult parsed = json::ParseJson(jsonSource, BuildJsonLimits(limits));
  if (const auto* err = std::get_if<json::JsonError>(&parsed)) {
    return Unexpected(EditorError{
        EditorErrorCode::ParseError,
        "JSON parse error at offset " + std::to_string(err->offset) + ": " + err->message});
  }

  const json::JsonValue& root = std::get<json::JsonValue>(parsed);
  if (!root.isObject()) {
    return Unexpected(EditorError{EditorErrorCode::ParseError, "Scene root must be a JSON object"});
  }

  const json::JsonValue* versionVal = root.find("version");
  if (versionVal == nullptr || !versionVal->toUInt64().has_value()) {
    return Unexpected(EditorError{EditorErrorCode::ParseError, "Scene missing integer version"});
  }

  EditorScene scene;
  scene.version = static_cast<uint32_t>(*versionVal->toUInt64());
  if (scene.version != EditorScene::kSchemaVersion) {
    return Unexpected(EditorError{EditorErrorCode::ParseError, "Unsupported scene schema version"});
  }

  if (const json::JsonValue* nameVal = root.find("name")) {
    if (!nameVal->isString()) {
      return Unexpected(EditorError{EditorErrorCode::ParseError, "Scene name must be a string"});
    }
    scene.name = *nameVal->asString();
  }

  if (const json::JsonValue* entitiesVal = root.find("entities")) {
    if (!entitiesVal->isArray()) {
      return Unexpected(EditorError{EditorErrorCode::ParseError, "entities must be an array"});
    }
    const auto& arr = *entitiesVal->asArray();
    if (arr.size() > limits.maxEntities) {
      return Unexpected(
          EditorError{EditorErrorCode::LimitExceeded, "Scene entity count exceeds limit"});
    }
    scene.entities.reserve(arr.size());
    for (const json::JsonValue& entVal : arr) {
      if (!entVal.isObject()) {
        return Unexpected(
            EditorError{EditorErrorCode::ParseError, "Each entity must be a JSON object"});
      }
      const json::JsonValue* idVal = entVal.find("id");
      if (idVal == nullptr || !idVal->toUInt64().has_value()) {
        return Unexpected(EditorError{EditorErrorCode::ParseError, "Entity missing numeric id"});
      }
      EditorSceneEntity entity;
      entity.id = StableId{*idVal->toUInt64()};
      if (const json::JsonValue* entName = entVal.find("name")) {
        if (!entName->isString()) {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "Entity name must be a string"});
        }
        entity.name = *entName->asString();
      }
      if (const json::JsonValue* parentVal = entVal.find("parent")) {
        if (!parentVal->isNull()) {
          if (!parentVal->toUInt64().has_value()) {
            return Unexpected(
                EditorError{EditorErrorCode::ParseError, "Entity parent must be a number"});
          }
          entity.parent = StableId{*parentVal->toUInt64()};
        }
      }
      if (const json::JsonValue* t2Val = entVal.find("transform2d")) {
        if (!t2Val->isObject()) {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "transform2d must be an object"});
        }
        Transform2D t2;
        if (const auto pos = ParseVec2Json(t2Val->find("position"))) {
          t2.position = *pos;
        } else {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "Invalid transform2d.position"});
        }
        if (const json::JsonValue* rotVal = t2Val->find("rotationRadians");
            rotVal != nullptr && rotVal->toDouble().has_value()) {
          t2.rotationRadians = *rotVal->toDouble();
        } else {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "Invalid transform2d.rotationRadians"});
        }
        if (const auto scl = ParseVec2Json(t2Val->find("scale"))) {
          t2.scale = *scl;
        } else {
          return Unexpected(EditorError{EditorErrorCode::ParseError, "Invalid transform2d.scale"});
        }
        entity.transform2d = t2;
      }
      if (const json::JsonValue* t3Val = entVal.find("transform3d")) {
        if (!t3Val->isObject()) {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "transform3d must be an object"});
        }
        Transform3D t3;
        if (const auto pos = ParseVec3Json(t3Val->find("position"))) {
          t3.position = *pos;
        } else {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "Invalid transform3d.position"});
        }
        if (const auto rot = ParseQuatJson(t3Val->find("rotation"))) {
          t3.rotation = *rot;
        } else {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "Invalid transform3d.rotation"});
        }
        if (const auto scl = ParseVec3Json(t3Val->find("scale"))) {
          t3.scale = *scl;
        } else {
          return Unexpected(EditorError{EditorErrorCode::ParseError, "Invalid transform3d.scale"});
        }
        entity.transform3d = t3;
      }
      if (const json::JsonValue* compsVal = entVal.find("components")) {
        if (!compsVal->isObject()) {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "components must be an object"});
        }
        const auto& compMembers = *compsVal->asObject();
        if (compMembers.size() > limits.maxComponentsPerEntity) {
          return Unexpected(
              EditorError{EditorErrorCode::LimitExceeded, "Entity component count exceeds limit"});
        }
        for (const json::JsonValue::Member& compMember : compMembers) {
          if (!compMember.value.isObject()) {
            return Unexpected(
                EditorError{EditorErrorCode::ParseError, "Component value must be an object"});
          }
          const auto& propMembers = *compMember.value.asObject();
          if (propMembers.size() > limits.maxPropertiesPerComponent) {
            return Unexpected(EditorError{EditorErrorCode::LimitExceeded,
                                          "Component property count exceeds limit"});
          }
          EditorPropertyMap propMap;
          for (const json::JsonValue::Member& propMember : propMembers) {
            propMap[propMember.key] = propMember.value;
          }
          entity.components.emplace(compMember.key, std::move(propMap));
        }
      }
      if (const json::JsonValue* prefabVal = entVal.find("prefab")) {
        if (!prefabVal->isObject()) {
          return Unexpected(EditorError{EditorErrorCode::ParseError, "prefab must be an object"});
        }
        const json::JsonValue* srcVal = prefabVal->find("source");
        if (srcVal == nullptr || !srcVal->isString()) {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "prefab.source must be a string"});
        }
        EditorPrefabRef prefabRef;
        prefabRef.source = *srcVal->asString();
        if (const json::JsonValue* ovVal = prefabVal->find("overrides")) {
          if (!ovVal->isArray()) {
            return Unexpected(
                EditorError{EditorErrorCode::ParseError, "prefab.overrides must be an array"});
          }
          const auto& ovArr = *ovVal->asArray();
          if (ovArr.size() > limits.maxPrefabOverrides) {
            return Unexpected(
                EditorError{EditorErrorCode::LimitExceeded, "Prefab override count exceeds limit"});
          }
          prefabRef.overrides.reserve(ovArr.size());
          for (const json::JsonValue& item : ovArr) {
            if (!item.isObject()) {
              return Unexpected(
                  EditorError{EditorErrorCode::ParseError, "Prefab override must be an object"});
            }
            EditorPrefabOverride ov;
            if (const auto* targetVal = item.find("target");
                targetVal != nullptr && targetVal->isString()) {
              ov.target = *targetVal->asString();
            }
            const auto* compVal = item.find("component");
            if (compVal == nullptr || !compVal->isString()) {
              return Unexpected(EditorError{EditorErrorCode::ParseError,
                                            "Prefab override missing string component"});
            }
            ov.component = *compVal->asString();
            if (const auto* propVal = item.find("property");
                propVal != nullptr && propVal->isString()) {
              ov.property = *propVal->asString();
            }
            if (const auto* remVal = item.find("remove"); remVal != nullptr && remVal->isBool()) {
              ov.remove = *remVal->asBool();
            }
            if (const auto* valVal = item.find("value")) {
              ov.value = *valVal;
            }
            prefabRef.overrides.push_back(std::move(ov));
          }
        }
        entity.prefab = std::move(prefabRef);
      }
      scene.entities.push_back(std::move(entity));
    }
  }

  if (const json::JsonValue* gridVal = root.find("tileGrid")) {
    if (!gridVal->isObject()) {
      return Unexpected(EditorError{EditorErrorCode::ParseError, "tileGrid must be an object"});
    }
    if (const auto* cs = gridVal->find("cellSize"); cs != nullptr && cs->toDouble().has_value()) {
      scene.tileGrid.cellSize = *cs->toDouble();
    }
    if (const auto* ts = gridVal->find("tileSetAsset"); ts != nullptr && ts->isString()) {
      scene.tileGrid.tileSetAsset = *ts->asString();
    }
    if (const auto* pz = gridVal->find("playPlaneZ"); pz != nullptr && pz->toInt64().has_value()) {
      scene.tileGrid.playPlaneZ = static_cast<int32_t>(*pz->toInt64());
    }
    if (const auto* cellsVal = gridVal->find("cells")) {
      if (!cellsVal->isArray()) {
        return Unexpected(
            EditorError{EditorErrorCode::ParseError, "tileGrid.cells must be an array"});
      }
      const auto& cellsArr = *cellsVal->asArray();
      if (cellsArr.size() > limits.maxTiles) {
        return Unexpected(
            EditorError{EditorErrorCode::LimitExceeded, "Scene tile count exceeds limit"});
      }
      for (const json::JsonValue& cellVal : cellsArr) {
        if (!cellVal.isObject()) {
          return Unexpected(
              EditorError{EditorErrorCode::ParseError, "Tile cell must be an object"});
        }
        const auto* xv = cellVal.find("x");
        const auto* yv = cellVal.find("y");
        const auto* zv = cellVal.find("z");
        const auto* idv = cellVal.find("tileId");
        if (xv == nullptr || yv == nullptr || zv == nullptr || idv == nullptr ||
            !xv->toInt64().has_value() || !yv->toInt64().has_value() ||
            !zv->toInt64().has_value() || !idv->isString()) {
          return Unexpected(EditorError{EditorErrorCode::ParseError, "Invalid tile cell fields"});
        }
        TileCoord coord{static_cast<int32_t>(*xv->toInt64()), static_cast<int32_t>(*yv->toInt64()),
                        static_cast<int32_t>(*zv->toInt64())};
        TileCell cell;
        cell.tileId = *idv->asString();
        if (const auto* rotv = cellVal.find("rotationSteps")) {
          if (!rotv->toUInt64().has_value() || *rotv->toUInt64() >= 4u) {
            return Unexpected(
                EditorError{EditorErrorCode::ParseError, "Invalid tile rotationSteps"});
          }
          cell.rotationSteps = static_cast<uint8_t>(*rotv->toUInt64());
        }
        scene.tileGrid.cells[coord] = std::move(cell);
      }
    }
  }

  if (EditorStatus status = ValidateEditorScene(scene, limits); !status.has_value()) {
    return Unexpected(std::move(status).error());
  }
  return scene;
}

EditorResult<std::string> SaveTileSetJson(const TileSetAsset& tileSet,
                                          const EditorSceneLimits& limits) {
  if (tileSet.tiles.size() > limits.maxPaletteTiles) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Tile set palette count exceeds limit"});
  }
  if (!IsFinite(tileSet.cellSize) || tileSet.cellSize <= 0.0) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidArgument, "Tile set cellSize must be finite and > 0"});
  }
  json::JsonValue root = json::JsonValue::MakeObject();
  root.set("version", json::JsonValue(uint64_t{1}));
  root.set("name", json::JsonValue(tileSet.name));
  root.set("cellSize", json::JsonValue(tileSet.cellSize));

  json::JsonValue::Array arr;
  arr.reserve(tileSet.tiles.size());
  for (const TilePaletteEntry& entry : tileSet.tiles) {
    if (entry.id.empty() || entry.id.size() > limits.maxNameLength) {
      return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Invalid tile palette ID"});
    }
    json::JsonValue obj = json::JsonValue::MakeObject();
    obj.set("id", json::JsonValue(entry.id));
    obj.set("label", json::JsonValue(entry.label));
    obj.set("builtinMesh", json::JsonValue(entry.builtinMesh));
    obj.set("meshAsset", json::JsonValue(entry.meshAsset));
    obj.set("collision", json::JsonValue(std::string(TileCollisionShapeName(entry.collision))));
    obj.set("height", json::JsonValue(entry.height));
    json::JsonValue::Array colArr;
    for (float c : entry.color) {
      colArr.emplace_back(static_cast<double>(c));
    }
    obj.set("color", json::JsonValue(std::move(colArr)));
    arr.push_back(std::move(obj));
  }
  root.set("tiles", json::JsonValue(std::move(arr)));

  json::JsonSerializeOptions options;
  options.indent = 2;
  options.sortObjectKeys = true;
  return json::SerializeJson(root, options);
}

EditorResult<TileSetAsset> LoadTileSetJson(std::string_view jsonSource,
                                           const EditorSceneLimits& limits) {
  if (jsonSource.size() > limits.maxBytes) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Tile set JSON exceeds maxBytes"});
  }
  const json::JsonResult parsed = json::ParseJson(jsonSource, BuildJsonLimits(limits));
  if (const auto* err = std::get_if<json::JsonError>(&parsed)) {
    return Unexpected(EditorError{EditorErrorCode::ParseError, err->message});
  }
  const json::JsonValue& root = std::get<json::JsonValue>(parsed);
  if (!root.isObject()) {
    return Unexpected(EditorError{EditorErrorCode::ParseError, "Tile set root must be an object"});
  }
  TileSetAsset tileSet;
  if (const auto* nameVal = root.find("name"); nameVal != nullptr && nameVal->isString()) {
    tileSet.name = *nameVal->asString();
  }
  if (const auto* csVal = root.find("cellSize");
      csVal != nullptr && csVal->toDouble().has_value()) {
    tileSet.cellSize = *csVal->toDouble();
  }
  if (!IsFinite(tileSet.cellSize) || tileSet.cellSize <= 0.0) {
    return Unexpected(EditorError{EditorErrorCode::ParseError, "Invalid tileSet cellSize"});
  }
  const auto* tilesVal = root.find("tiles");
  if (tilesVal == nullptr || !tilesVal->isArray()) {
    return Unexpected(EditorError{EditorErrorCode::ParseError, "Tile set missing tiles array"});
  }
  const auto& tilesArr = *tilesVal->asArray();
  if (tilesArr.size() > limits.maxPaletteTiles) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Tile set palette count exceeds limit"});
  }
  std::set<std::string> seenIds;
  tileSet.tiles.reserve(tilesArr.size());
  for (const json::JsonValue& item : tilesArr) {
    if (!item.isObject()) {
      return Unexpected(EditorError{EditorErrorCode::ParseError, "Tile entry must be an object"});
    }
    const auto* idVal = item.find("id");
    if (idVal == nullptr || !idVal->isString() || idVal->asString()->empty()) {
      return Unexpected(EditorError{EditorErrorCode::ParseError, "Tile entry missing id"});
    }
    if (!seenIds.insert(*idVal->asString()).second) {
      return Unexpected(
          EditorError{EditorErrorCode::AlreadyExists, "Duplicate tile ID in tile set"});
    }
    TilePaletteEntry entry;
    entry.id = *idVal->asString();
    entry.label = entry.id;
    if (const auto* lbl = item.find("label"); lbl != nullptr && lbl->isString()) {
      entry.label = *lbl->asString();
    }
    if (const auto* bm = item.find("builtinMesh"); bm != nullptr && bm->isString()) {
      entry.builtinMesh = *bm->asString();
    }
    if (const auto* ma = item.find("meshAsset"); ma != nullptr && ma->isString()) {
      entry.meshAsset = *ma->asString();
    }
    if (const auto* col = item.find("collision"); col != nullptr && col->isString()) {
      const auto parsedCol = ParseTileCollisionShape(*col->asString());
      if (!parsedCol.has_value()) {
        return Unexpected(EditorError{EditorErrorCode::ParseError, "Unknown tile collision shape"});
      }
      entry.collision = *parsedCol;
    }
    if (const auto* h = item.find("height"); h != nullptr && h->toDouble().has_value()) {
      if (!IsFinite(*h->toDouble()) || *h->toDouble() <= 0.0) {
        return Unexpected(EditorError{EditorErrorCode::ParseError, "Invalid tile height"});
      }
      entry.height = *h->toDouble();
    }
    if (const auto* clr = item.find("color");
        clr != nullptr && clr->isArray() && clr->asArray()->size() == 4u) {
      for (size_t i = 0; i < 4u; ++i) {
        const auto c = (*clr->asArray())[i].toDouble();
        if (!c.has_value() || !IsFinite(*c)) {
          return Unexpected(EditorError{EditorErrorCode::ParseError, "Invalid tile color"});
        }
        entry.color[i] = static_cast<float>(std::clamp(*c, 0.0, 1.0));
      }
    }
    tileSet.tiles.push_back(std::move(entry));
  }
  return tileSet;
}

}  // namespace donner::engine
