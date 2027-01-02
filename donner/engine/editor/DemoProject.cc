#include "donner/engine/editor/DemoProject.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "donner/engine/editor/EditorProject.h"
#include "donner/engine/editor/EditorSceneSerializer.h"
#include "donner/engine/editor/TilePainter.h"

namespace donner::engine {

namespace {

constexpr std::string_view kExplorerSvg =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 160" width="128" height="160">
  <rect id="shadow" x="34" y="142" width="60" height="10" rx="5" fill="#18202c" opacity="0.55"/>
  <rect id="body" x="38" y="64" width="52" height="62" rx="16" fill="#31c6b3" stroke="#18202c" stroke-width="5"/>
  <circle id="head" cx="64" cy="40" r="24" fill="#f3d2b3" stroke="#18202c" stroke-width="5"/>
  <path id="visor" d="M44 34 Q64 22 84 34 L82 44 Q64 38 46 44 Z" fill="#4c8df6" stroke="#18202c" stroke-width="4"/>
  <circle id="eye_left" cx="55" cy="44" r="3.5" fill="#18202c"/>
  <circle id="eye_right" cx="73" cy="44" r="3.5" fill="#18202c"/>
  <rect id="scarf" x="40" y="60" width="48" height="12" rx="6" fill="#e3b341" stroke="#18202c" stroke-width="4"/>
  <rect id="boot_left" x="42" y="122" width="18" height="20" rx="6" fill="#2c3442" stroke="#18202c" stroke-width="4"/>
  <rect id="boot_right" x="68" y="122" width="18" height="20" rx="6" fill="#2c3442" stroke="#18202c" stroke-width="4"/>
</svg>
)svg";

constexpr std::string_view kSignpostSvg =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 160" width="128" height="160">
  <rect id="post" x="56" y="48" width="16" height="98" rx="4" fill="#8b6240" stroke="#18202c" stroke-width="5"/>
  <polygon id="board" points="22,26 98,26 114,44 98,62 22,62" fill="#e3b341" stroke="#18202c" stroke-width="5"/>
  <line id="stripe_top" x1="34" y1="39" x2="88" y2="39" stroke="#18202c" stroke-width="5" stroke-linecap="round"/>
  <line id="stripe_bot" x1="34" y1="50" x2="74" y2="50" stroke="#18202c" stroke-width="5" stroke-linecap="round"/>
</svg>
)svg";

constexpr std::string_view kMinimalCubeGltf = R"json({
  "asset": {
    "version": "2.0",
    "generator": "Donner Engine Editor Demo"
  },
  "scene": 0,
  "scenes": [
    {
      "name": "CrateProp",
      "nodes": [0]
    }
  ],
  "nodes": [
    {
      "name": "CrateMesh",
      "mesh": 0
    }
  ],
  "meshes": [
    {
      "name": "UnitCrate",
      "primitives": [
        {
          "attributes": {},
          "mode": 4
        }
      ]
    }
  ]
}
)json";

class DemoWalkerSystem final : public System {
public:
  std::string_view name() const override { return "DemoWalkerSystem"; }

  void step(World& world, const StepContext& context) override {
    for (Entity entity : world.entitiesById()) {
      auto* comps = world.registry().try_get<RuntimeSceneComponents>(entity);
      auto* t3 = world.registry().try_get<Transform3D>(entity);
      if (comps == nullptr || t3 == nullptr) {
        continue;
      }
      auto it = comps->components.find("WalkerController");
      if (it == comps->components.end()) {
        continue;
      }
      EditorPropertyMap& props = it->second;
      const double speed =
          props.count("moveSpeed") > 0 ? props.at("moveSpeed").toDouble().value_or(2.8) : 2.8;
      const double span =
          props.count("patrolSpan") > 0 ? props.at("patrolSpan").toDouble().value_or(3.5) : 3.5;
      const bool autoWalk = props.count("autoWalk") > 0 && props.at("autoWalk").isBool()
                                ? *props.at("autoWalk").asBool()
                                : true;

      double dir = 1.0;
      if (props.count("direction") > 0 && props.at("direction").isString() &&
          *props.at("direction").asString() == "left") {
        dir = -1.0;
      }

      if (autoWalk) {
        t3->position.x += dir * speed * context.stepSeconds;
        if (t3->position.x > span) {
          t3->position.x = span;
          props["direction"] = json::JsonValue(std::string("left"));
        } else if (t3->position.x < -span) {
          t3->position.x = -span;
          props["direction"] = json::JsonValue(std::string("right"));
        }
        const double strideBob =
            std::abs(std::sin(static_cast<double>(context.stepIndex) * 0.25)) * 0.12;
        t3->position.y = 1.0 + strideBob;
      }
    }
  }
};

}  // namespace

EditorStatus CreateDemoProject(const std::filesystem::path& projectDir) {
  std::error_code ec;
  std::filesystem::create_directories(projectDir, ec);
  if (ec) {
    return Unexpected(
        EditorError{EditorErrorCode::IoError, "Failed to create demo project directory"});
  }

  auto maybeProject = EditorProject::Open(projectDir);
  if (!maybeProject.has_value()) {
    return Unexpected(std::move(maybeProject).error());
  }
  EditorProject& project = *maybeProject;

  if (auto r = project.importAssetBytes("art/explorer.svg", kExplorerSvg); !r.has_value()) {
    return Unexpected(std::move(r).error());
  }
  if (auto r = project.importAssetBytes("art/signpost.svg", kSignpostSvg); !r.has_value()) {
    return Unexpected(std::move(r).error());
  }
  if (auto r = project.importAssetBytes("models/crate.gltf", kMinimalCubeGltf); !r.has_value()) {
    return Unexpected(std::move(r).error());
  }

  const TileSetAsset tileSet = MakeDefaultTileSet();
  auto tileSetJson = SaveTileSetJson(tileSet);
  if (!tileSetJson.has_value()) {
    return Unexpected(std::move(tileSetJson).error());
  }
  if (auto r = project.importAssetBytes("tilesets/stage.tileset.json", *tileSetJson);
      !r.has_value()) {
    return Unexpected(std::move(r).error());
  }

  EditorScene cratePrefab;
  cratePrefab.name = "SupplyCrate";
  EditorSceneEntity crateProto;
  crateProto.id = StableId{1};
  crateProto.name = "SupplyCrate";
  crateProto.transform3d = Transform3D{};
  crateProto.components["MeshRenderer"] = {
      {"meshAsset", json::JsonValue(std::string("models/crate.gltf"))},
      {"color",
       json::JsonValue(json::JsonValue::Array{json::JsonValue(0.84), json::JsonValue(0.64),
                                              json::JsonValue(0.42), json::JsonValue(1.0)})},
      {"castShadow", json::JsonValue(true)},
  };
  cratePrefab.entities.push_back(crateProto);
  auto prefabJson = SaveEditorSceneJson(cratePrefab);
  if (!prefabJson.has_value()) {
    return Unexpected(std::move(prefabJson).error());
  }
  if (auto r = project.importAssetBytes("prefabs/crate.prefab.json", *prefabJson); !r.has_value()) {
    return Unexpected(std::move(r).error());
  }

  EditorScene scene;
  scene.name = "DemoStage";
  scene.tileGrid.cellSize = 1.0;
  scene.tileGrid.tileSetAsset = "tilesets/stage.tileset.json";
  scene.tileGrid.playPlaneZ = 0;

  for (int32_t x = -4; x <= 4; ++x) {
    scene.tileGrid.cells[TileCoord{x, 0, 0}] = TileCell{"ground", 0};
    scene.tileGrid.cells[TileCoord{x, 0, -1}] = TileCell{"backdrop", 0};
  }
  scene.tileGrid.cells[TileCoord{2, 1, 0}] = TileCell{"ramp_right", 0};
  scene.tileGrid.cells[TileCoord{3, 1, 0}] = TileCell{"stone", 0};
  scene.tileGrid.cells[TileCoord{4, 1, 0}] = TileCell{"stone", 0};
  scene.tileGrid.cells[TileCoord{-3, 2, 0}] = TileCell{"slab", 0};
  scene.tileGrid.cells[TileCoord{-2, 2, 0}] = TileCell{"slab", 0};

  EditorSceneEntity stageRoot;
  stageRoot.id = StableId{1};
  stageRoot.name = "StageProps";
  stageRoot.transform3d = Transform3D{};
  scene.entities.push_back(stageRoot);

  EditorSceneEntity explorer;
  explorer.id = StableId{2};
  explorer.name = "Explorer";
  explorer.transform3d = Transform3D{.position = {-1.5, 1.0, 0.0}};
  explorer.components["AssetInstance"] = {
      {"assetPath", json::JsonValue(std::string("art/explorer.svg"))},
      {"assetType", json::JsonValue(std::string("svg"))},
  };
  explorer.components["SvgSprite"] = {
      {"asset", json::JsonValue(std::string("art/explorer.svg"))},
      {"width", json::JsonValue(1.4)},
      {"height", json::JsonValue(1.8)},
      {"faceCamera", json::JsonValue(true)},
  };
  explorer.components["WalkerController"] = {
      {"moveSpeed", json::JsonValue(3.2)},
      {"patrolSpan", json::JsonValue(3.5)},
      {"direction", json::JsonValue(std::string("right"))},
      {"autoWalk", json::JsonValue(true)},
  };
  scene.entities.push_back(explorer);

  EditorSceneEntity signpost;
  signpost.id = StableId{3};
  signpost.name = "TrailSign";
  signpost.parent = StableId{1};
  signpost.transform3d = Transform3D{.position = {3.5, 2.0, 0.0}};
  signpost.components["AssetInstance"] = {
      {"assetPath", json::JsonValue(std::string("art/signpost.svg"))},
      {"assetType", json::JsonValue(std::string("svg"))},
  };
  signpost.components["SvgSprite"] = {
      {"asset", json::JsonValue(std::string("art/signpost.svg"))},
      {"width", json::JsonValue(1.2)},
      {"height", json::JsonValue(1.6)},
      {"faceCamera", json::JsonValue(true)},
  };
  scene.entities.push_back(signpost);

  EditorSceneEntity crate;
  crate.id = StableId{4};
  crate.name = "SupplyCrate";
  crate.parent = StableId{1};
  crate.transform3d = Transform3D{.position = {-3.0, 1.45, -1.0}};
  crate.prefab = EditorPrefabRef{.source = "prefabs/crate.prefab.json", .overrides = {}};
  crate.components["AssetInstance"] = {
      {"assetPath", json::JsonValue(std::string("prefabs/crate.prefab.json"))},
      {"assetType", json::JsonValue(std::string("prefab"))},
  };
  crate.components["MeshRenderer"] = crateProto.components["MeshRenderer"];
  scene.entities.push_back(crate);

  auto sceneJson = SaveEditorSceneJson(scene);
  if (!sceneJson.has_value()) {
    return Unexpected(std::move(sceneJson).error());
  }
  if (auto r = project.importAssetBytes("scenes/demo_stage.scene.json", *sceneJson);
      !r.has_value()) {
    return Unexpected(std::move(r).error());
  }
  return {};
}

void DemoWalkerGameModule::registerComponents(ComponentRegistry& registry) {
  (void)registry.registerComponent(ComponentDesc{
      .typeName = "WalkerController",
      .displayName = "Walker Controller",
      .category = "Gameplay",
      .fields =
          {
              ComponentFieldDesc{
                  .name = "moveSpeed",
                  .label = "Move Speed",
                  .kind = ComponentFieldKind::Float,
                  .unit = "m/s",
                  .minValue = 0.5,
                  .maxValue = 12.0,
                  .hasRange = true,
                  .step = 0.1,
                  .defaultValue = json::JsonValue(3.2),
              },
              ComponentFieldDesc{
                  .name = "patrolSpan",
                  .label = "Patrol Span",
                  .kind = ComponentFieldKind::Float,
                  .unit = "m",
                  .minValue = 1.0,
                  .maxValue = 10.0,
                  .hasRange = true,
                  .step = 0.25,
                  .defaultValue = json::JsonValue(3.5),
              },
              ComponentFieldDesc{
                  .name = "direction",
                  .label = "Facing",
                  .kind = ComponentFieldKind::Enum,
                  .enumOptions = {"right", "left"},
                  .defaultValue = json::JsonValue(std::string("right")),
              },
              ComponentFieldDesc{
                  .name = "autoWalk",
                  .label = "Auto Walk",
                  .kind = ComponentFieldKind::Bool,
                  .defaultValue = json::JsonValue(true),
              },
          },
  });
}

void DemoWalkerGameModule::createSystems(SystemScheduler& scheduler) {
  scheduler.add(std::make_unique<DemoWalkerSystem>(), 100);
}

void DemoWalkerGameModule::start(World&, const EditorScene&) {}

void DemoWalkerGameModule::stop(World&) {}

}  // namespace donner::engine
