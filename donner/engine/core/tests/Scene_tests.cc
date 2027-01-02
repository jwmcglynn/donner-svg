#include "donner/engine/core/Scene.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <map>
#include <string>

namespace donner::engine {
namespace {

using testing::HasSubstr;

Scene MakeSampleSvgScene() {
  Scene scene;
  scene.format = SceneFormat::Svg;
  scene.name = "meadow";
  scene.svgRootAttributes["viewBox"] = "0 0 800 600";

  SceneEntity hero;
  hero.id = StableId{1};
  hero.name = "hero";
  hero.svgTag = "g";
  hero.svgId = "hero-node";
  hero.svgAttributes["class"] = "actor";
  hero.transform2d = Transform2D{
      .position = Vector2d(100.5, 200.25), .rotationRadians = 0.5, .scale = Vector2d(2.0, 2.0)};
  hero.components["health"]["hp"] = json::JsonValue(int64_t{100});
  hero.components["health"]["invulnerable"] = json::JsonValue(false);
  hero.components["sprite"]["asset"] = json::JsonValue(std::string("sprites/hero.svg#idle"));

  SceneEntity weapon;
  weapon.id = StableId{2};
  weapon.name = "weapon";
  weapon.parent = StableId{1};
  weapon.svgTag = "use";
  weapon.svgAttributes["href"] = "#sword";
  weapon.transform2d = Transform2D{.position = Vector2d(12.0, -4.0)};
  weapon.components["damage"]["amount"] = json::JsonValue(int64_t{15});

  scene.entities.push_back(std::move(hero));
  scene.entities.push_back(std::move(weapon));
  return scene;
}

Scene MakeSampleJson3dScene() {
  Scene scene;
  scene.format = SceneFormat::Json3d;
  scene.name = "arena3d";

  SceneEntity ground;
  ground.id = StableId{1};
  ground.name = "ground";
  ground.transform3d = Transform3D{.position = {0.0, -1.0, 0.0},
                                   .rotation = Quaterniond::Identity(),
                                   .scale = {10.0, 1.0, 10.0}};
  ground.components["mesh"]["asset"] = json::JsonValue(std::string("meshes/tile.glb"));
  ground.components["mesh"]["castShadow"] = json::JsonValue(false);

  SceneEntity pillar;
  pillar.id = StableId{2};
  pillar.name = "pillar";
  pillar.parent = StableId{1};
  pillar.transform3d = Transform3D{.position = {2.5, 1.0, -3.0}};
  pillar.components["collider"]["radius"] = json::JsonValue(0.75);

  scene.entities.push_back(std::move(ground));
  scene.entities.push_back(std::move(pillar));
  return scene;
}

}  // namespace

TEST(SceneTest, SvgSaveLoadRoundTripAndDeterministicBytes) {
  const Scene original = MakeSampleSvgScene();
  const ParseResult<std::string> saved1 = SaveScene(original);
  ASSERT_FALSE(saved1.hasError()) << saved1.error();
  EXPECT_THAT(saved1.result(), HasSubstr(std::string(kEngineNamespaceUri)));

  const ParseResult<Scene> reloaded = LoadScene(saved1.result());
  ASSERT_FALSE(reloaded.hasError()) << reloaded.error();
  EXPECT_EQ(reloaded.result(), original);

  const ParseResult<std::string> saved2 = SaveScene(reloaded.result());
  ASSERT_FALSE(saved2.hasError()) << saved2.error();
  EXPECT_EQ(saved1.result(), saved2.result());

  // Reversing entity insertion order still yields identical canonical bytes.
  Scene reordered = original;
  std::swap(reordered.entities[0], reordered.entities[1]);
  const ParseResult<std::string> savedReordered = SaveScene(reordered);
  ASSERT_FALSE(savedReordered.hasError()) << savedReordered.error();
  EXPECT_EQ(savedReordered.result(), saved1.result());
}

TEST(SceneTest, Json3dSaveLoadRoundTripAndDeterministicBytes) {
  const Scene original = MakeSampleJson3dScene();
  const ParseResult<std::string> saved1 = SaveScene(original);
  ASSERT_FALSE(saved1.hasError()) << saved1.error();

  const ParseResult<Scene> reloaded = LoadScene(saved1.result());
  ASSERT_FALSE(reloaded.hasError()) << reloaded.error();
  EXPECT_EQ(reloaded.result(), original);

  const ParseResult<std::string> saved2 = SaveScene(reloaded.result());
  ASSERT_FALSE(saved2.hasError()) << saved2.error();
  EXPECT_EQ(saved1.result(), saved2.result());

  Scene reordered = original;
  std::swap(reordered.entities[0], reordered.entities[1]);
  const ParseResult<std::string> savedReordered = SaveScene(reordered);
  ASSERT_FALSE(savedReordered.hasError()) << savedReordered.error();
  EXPECT_EQ(savedReordered.result(), saved1.result());
}

TEST(SceneTest, SvgShorthandComponentAndCustomPrefix) {
  constexpr std::string_view kSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg"
     xmlns:eng="https://donner.dev/ns/engine/1"
     eng:version="1"
     viewBox="0 0 100 100">
  <rect x="0" y="0" width="100" height="100" fill="white"/>
  <g id="player" eng:id="5" eng:name="player" eng:position="10 20"
     eng:component="spawn" eng:data='{"team":1}'/>
</svg>
)svg";

  const ParseResult<Scene> loaded = LoadSvgScene(kSvg);
  ASSERT_FALSE(loaded.hasError()) << loaded.error();
  ASSERT_EQ(loaded.result().entities.size(), 1u);
  const SceneEntity& ent = loaded.result().entities[0];
  EXPECT_EQ(ent.id, StableId{5});
  EXPECT_EQ(ent.name, "player");
  EXPECT_EQ(ent.svgId, "player");
  ASSERT_TRUE(ent.transform2d.has_value());
  EXPECT_EQ(ent.transform2d->position, Vector2d(10.0, 20.0));
  ASSERT_TRUE(ent.components.contains("spawn"));
  EXPECT_EQ(ent.components.at("spawn").at("team").toInt64(), 1);
}

TEST(SceneTest, PlainSvgWithoutEngineNamespaceLoadsEmpty) {
  const ParseResult<Scene> loaded = LoadSvgScene(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect width="10" height="10"/></svg>)svg");
  ASSERT_FALSE(loaded.hasError()) << loaded.error();
  EXPECT_TRUE(loaded.result().entities.empty());
}

TEST(SceneTest, SvgDiagnosticsReportLineAndColumn) {
  // Wrong namespace URI on line 2.
  {
    constexpr std::string_view kWrongNs =
        "<svg xmlns=\"http://www.w3.org/2000/svg\"\n"
        "     xmlns:engine=\"https://example.invalid/wrong/1\"/>\n";
    const ParseResult<Scene> res = LoadSvgScene(kWrongNs);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_EQ(res.error().range.start.lineInfo->line, 2u);
    EXPECT_GT(res.error().range.start.lineInfo->offsetOnLine, 0u);
  }

  // Missing engine:id on line 3.
  {
    constexpr std::string_view kMissingId =
        "<svg xmlns=\"http://www.w3.org/2000/svg\"\n"
        "     xmlns:engine=\"https://donner.dev/ns/engine/1\">\n"
        "  <g engine:component=\"bad\"/>\n"
        "</svg>\n";
    const ParseResult<Scene> res = LoadSvgScene(kMissingId);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_EQ(res.error().range.start.lineInfo->line, 3u);
    EXPECT_EQ(res.error().range.start.lineInfo->offsetOnLine, 2u);
  }

  // Duplicate engine:id on line 4.
  {
    constexpr std::string_view kDupId =
        "<svg xmlns=\"http://www.w3.org/2000/svg\"\n"
        "     xmlns:engine=\"https://donner.dev/ns/engine/1\">\n"
        "  <g engine:id=\"7\"/>\n"
        "  <g engine:id=\"7\"/>\n"
        "</svg>\n";
    const ParseResult<Scene> res = LoadSvgScene(kDupId);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_EQ(res.error().range.start.lineInfo->line, 4u);
  }

  // Unsupported version on line 2.
  {
    constexpr std::string_view kBadVer =
        "<svg xmlns=\"http://www.w3.org/2000/svg\"\n"
        "     xmlns:engine=\"https://donner.dev/ns/engine/1\" engine:version=\"99\"/>\n";
    const ParseResult<Scene> res = LoadSvgScene(kBadVer);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_EQ(res.error().range.start.lineInfo->line, 2u);
  }

  // Malformed XML on line 3.
  {
    constexpr std::string_view kBadXml =
        "<svg xmlns=\"http://www.w3.org/2000/svg\"\n"
        "     xmlns:engine=\"https://donner.dev/ns/engine/1\">\n"
        "  <g engine:id=\"1\">\n"
        "</svg>\n";
    const ParseResult<Scene> res = LoadSvgScene(kBadXml);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_GE(res.error().range.start.lineInfo->line, 3u);
  }
}

TEST(SceneTest, JsonDiagnosticsReportLineAndColumn) {
  // Syntax error on line 3.
  {
    constexpr std::string_view kBadJson =
        "{\n"
        "  \"version\": 1,\n"
        "  \"entities\": [ ! ]\n"
        "}\n";
    const ParseResult<Scene> res = LoadJsonScene(kBadJson);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_EQ(res.error().range.start.lineInfo->line, 3u);
    EXPECT_EQ(res.error().range.start.lineInfo->offsetOnLine, 16u);
  }

  // Duplicate key rejected.
  {
    constexpr std::string_view kDupKey =
        "{\n"
        "  \"version\": 1,\n"
        "  \"version\": 1\n"
        "}\n";
    const ParseResult<Scene> res = LoadJsonScene(kDupKey);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_EQ(res.error().range.start.lineInfo->line, 3u);
  }

  // Dangling parent on line 5.
  {
    constexpr std::string_view kBadParent =
        "{\n"
        "  \"version\": 1,\n"
        "  \"entities\": [\n"
        "    {\n"
        "      \"id\": 1,\n"
        "      \"parent\": 999\n"
        "    }\n"
        "  ]\n"
        "}\n";
    const ParseResult<Scene> res = LoadJsonScene(kBadParent);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_EQ(res.error().range.start.lineInfo->line, 6u);
  }

  // Parent cycle rejected.
  {
    constexpr std::string_view kCycle =
        "{\n"
        "  \"version\": 1,\n"
        "  \"entities\": [\n"
        "    {\"id\": 1, \"parent\": 2},\n"
        "    {\"id\": 2, \"parent\": 1}\n"
        "  ]\n"
        "}\n";
    EXPECT_TRUE(LoadJsonScene(kCycle).hasError());
  }

  // Unknown field rejected.
  {
    constexpr std::string_view kUnknown =
        "{\n"
        "  \"version\": 1,\n"
        "  \"extra\": true\n"
        "}\n";
    const ParseResult<Scene> res = LoadJsonScene(kUnknown);
    ASSERT_TRUE(res.hasError());
    ASSERT_TRUE(res.error().range.start.lineInfo.has_value());
    EXPECT_EQ(res.error().range.start.lineInfo->line, 3u);
  }
}

TEST(SceneTest, LimitsAreEnforced) {
  SceneLimits small;
  small.maxBytes = 64;
  EXPECT_TRUE(LoadScene(std::string(100, ' '), small).hasError());

  SceneLimits maxEnt;
  maxEnt.maxEntities = 1;
  EXPECT_TRUE(SaveScene(MakeSampleJson3dScene(), maxEnt).hasError());
  const std::string savedJson = SaveScene(MakeSampleJson3dScene()).result();
  EXPECT_TRUE(LoadJsonScene(savedJson, maxEnt).hasError());

  const std::string savedSvg = SaveScene(MakeSampleSvgScene()).result();
  EXPECT_TRUE(LoadSvgScene(savedSvg, maxEnt).hasError());

  SceneLimits maxDepth;
  maxDepth.maxDepth = 1;
  EXPECT_TRUE(LoadJsonScene(savedJson, maxDepth).hasError());
  EXPECT_TRUE(LoadSvgScene(savedSvg, maxDepth).hasError());

  // Non-finite numbers rejected on save.
  Scene badFloat = MakeSampleSvgScene();
  badFloat.entities[0].transform2d->position.x = std::numeric_limits<double>::quiet_NaN();
  EXPECT_TRUE(SaveScene(badFloat).hasError());
}

TEST(SceneTest, PrefabsResolveWithOverridesAndNesting) {
  // Base turret prefab.
  Scene turretPrefab;
  turretPrefab.format = SceneFormat::Json3d;
  SceneEntity barrel;
  barrel.id = StableId{1};
  barrel.name = "barrel";
  barrel.transform3d = Transform3D{.position = {0, 0, 1}};
  barrel.components["gun"]["rate"] = json::JsonValue(2.0);
  barrel.components["gun"]["ammo"] = json::JsonValue(int64_t{10});
  turretPrefab.entities.push_back(barrel);

  // Tank prefab containing a nested turret prefab.
  Scene tankPrefab;
  tankPrefab.format = SceneFormat::Json3d;
  SceneEntity hull;
  hull.id = StableId{1};
  hull.name = "tank";
  hull.components["armor"]["value"] = json::JsonValue(int64_t{50});
  hull.components["obsolete"]["flag"] = json::JsonValue(true);
  SceneEntity turretSlot;
  turretSlot.id = StableId{2};
  turretSlot.name = "turret";
  turretSlot.parent = StableId{1};
  turretSlot.prefab = PrefabRef{"turret.prefab.json", {}};
  tankPrefab.entities.push_back(hull);
  tankPrefab.entities.push_back(turretSlot);

  // Main scene with two tank instances and overrides.
  Scene level;
  level.format = SceneFormat::Json3d;
  SceneEntity tankA;
  tankA.id = StableId{10};
  tankA.name = "alpha";
  tankA.transform3d = Transform3D{.position = {5, 0, 0}};
  PrefabRef refA;
  refA.source = "tank.prefab.json";
  refA.overrides.push_back(PrefabOverride{
      .target = "",
      .component = "armor",
      .property = "value",
      .value = json::JsonValue(int64_t{80}),
  });
  refA.overrides.push_back(PrefabOverride{
      .target = "",
      .component = "obsolete",
      .remove = true,
  });
  refA.overrides.push_back(PrefabOverride{
      .target = "turret",
      .component = "@transform3d",
      .property = "position",
      .value = json::JsonValue(
          json::JsonValue::Array{json::JsonValue(0.0), json::JsonValue(2.0), json::JsonValue(0.0)}),
  });
  refA.overrides.push_back(PrefabOverride{
      .target = "turret",
      .component = "gun",
      .property = "rate",
      .value = json::JsonValue(4.5),
  });
  tankA.prefab = std::move(refA);
  level.entities.push_back(std::move(tankA));

  // Verify prefab + overrides round-trip through JSON and SVG save/load, and that override
  // ordering produces identical saved bytes.
  const ParseResult<std::string> savedJson = SaveScene(level);
  ASSERT_FALSE(savedJson.hasError()) << savedJson.error();
  const ParseResult<Scene> loadedJson = LoadScene(savedJson.result());
  ASSERT_FALSE(loadedJson.hasError()) << loadedJson.error();
  EXPECT_EQ(loadedJson.result(), level);

  Scene reversedOverrides = level;
  std::reverse(reversedOverrides.entities[0].prefab->overrides.begin(),
               reversedOverrides.entities[0].prefab->overrides.end());
  EXPECT_EQ(SaveScene(reversedOverrides).result(), savedJson.result());

  Scene svgLevel = level;
  svgLevel.format = SceneFormat::Svg;
  const ParseResult<std::string> savedSvg = SaveScene(svgLevel);
  ASSERT_FALSE(savedSvg.hasError()) << savedSvg.error();
  const ParseResult<Scene> loadedSvg = LoadScene(savedSvg.result());
  ASSERT_FALSE(loadedSvg.hasError()) << loadedSvg.error();
  EXPECT_EQ(loadedSvg.result(), svgLevel);

  std::map<std::string, Scene> prefabs{
      {"turret.prefab.json", turretPrefab},
      {"tank.prefab.json", tankPrefab},
  };
  PrefabResolver resolver = [&](std::string_view src) -> ParseResult<Scene> {
    const auto it = prefabs.find(std::string(src));
    if (it == prefabs.end()) {
      return ParseDiagnostic::Error(RcString("missing prefab"), FileOffset::Offset(0));
    }
    return it->second;
  };

  const ParseResult<Scene> resolved = ResolvePrefabs(level, resolver);
  ASSERT_FALSE(resolved.hasError()) << resolved.error();
  ASSERT_EQ(resolved.result().entities.size(), 2u);

  const SceneEntity* resolvedAlpha = resolved.result().find(StableId{10});
  ASSERT_NE(resolvedAlpha, nullptr);
  EXPECT_EQ(resolvedAlpha->name, "alpha");
  EXPECT_EQ(resolvedAlpha->components.at("armor").at("value").toInt64(), 80);
  EXPECT_FALSE(resolvedAlpha->components.contains("obsolete"));
  EXPECT_FALSE(resolvedAlpha->prefab.has_value());

  const SceneEntity* resolvedTurret = resolved.result().findByName("turret");
  ASSERT_NE(resolvedTurret, nullptr);
  EXPECT_EQ(resolvedTurret->parent, StableId{10});
  EXPECT_DOUBLE_EQ(*resolvedTurret->components.at("gun").at("rate").toDouble(), 4.5);
  EXPECT_EQ(resolvedTurret->components.at("gun").at("ammo").toInt64(), 10);
  ASSERT_TRUE(resolvedTurret->transform3d.has_value());
  EXPECT_EQ(resolvedTurret->transform3d->position, (Vector3d{0, 2, 0}));
  // Target by #id, @name, and @transform2d overrides.
  Scene cardPrefab;
  cardPrefab.format = SceneFormat::Svg;
  SceneEntity cardRoot;
  cardRoot.id = StableId{1};
  cardRoot.name = "card";
  cardRoot.transform2d = Transform2D{.position = Vector2d(1.0, 2.0)};
  SceneEntity label;
  label.id = StableId{7};
  label.name = "label";
  label.parent = StableId{1};
  label.components["text"]["value"] = json::JsonValue(std::string("old"));
  cardPrefab.entities.push_back(cardRoot);
  cardPrefab.entities.push_back(label);

  Scene board;
  board.format = SceneFormat::Svg;
  SceneEntity slot;
  slot.id = StableId{1};
  PrefabRef slotRef;
  slotRef.source = "card.prefab.svg";
  slotRef.overrides.push_back(PrefabOverride{
      .target = "",
      .component = "@name",
      .value = json::JsonValue(std::string("banner")),
  });
  slotRef.overrides.push_back(PrefabOverride{
      .target = "",
      .component = "@transform2d",
      .property = "position",
      .value =
          json::JsonValue(json::JsonValue::Array{json::JsonValue(40.0), json::JsonValue(50.0)}),
  });
  slotRef.overrides.push_back(PrefabOverride{
      .target = "#7",
      .component = "text",
      .property = "value",
      .value = json::JsonValue(std::string("updated")),
  });
  slot.prefab = std::move(slotRef);
  board.entities.push_back(std::move(slot));

  const ParseResult<Scene> resolvedBoard =
      ResolvePrefabs(board, [&](std::string_view) -> ParseResult<Scene> { return cardPrefab; });
  ASSERT_FALSE(resolvedBoard.hasError()) << resolvedBoard.error();
  const SceneEntity* banner = resolvedBoard.result().find(StableId{1});
  ASSERT_NE(banner, nullptr);
  EXPECT_EQ(banner->name, "banner");
  ASSERT_TRUE(banner->transform2d.has_value());
  EXPECT_EQ(banner->transform2d->position, Vector2d(40.0, 50.0));
  const SceneEntity* resolvedLabel = resolvedBoard.result().findByName("label");
  ASSERT_NE(resolvedLabel, nullptr);
  EXPECT_EQ(*resolvedLabel->components.at("text").at("value").asString(), "updated");
}

TEST(SceneTest, PrefabCycleAndMissingTargetAreRefused) {
  Scene a;
  a.format = SceneFormat::Json3d;
  SceneEntity e;
  e.id = StableId{1};
  e.prefab = PrefabRef{"b.prefab.json", {}};
  a.entities.push_back(e);

  Scene b;
  b.format = SceneFormat::Json3d;
  SceneEntity e2;
  e2.id = StableId{1};
  e2.prefab = PrefabRef{"a.prefab.json", {}};
  b.entities.push_back(e2);

  PrefabResolver cycleResolver = [&](std::string_view src) -> ParseResult<Scene> {
    if (src == "b.prefab.json") {
      return b;
    }
    return a;
  };
  EXPECT_TRUE(ResolvePrefabs(a, cycleResolver).hasError());

  // Unknown override target fails closed.
  Scene leaf;
  leaf.format = SceneFormat::Json3d;
  SceneEntity leafRoot;
  leafRoot.id = StableId{1};
  leafRoot.name = "root";
  leaf.entities.push_back(leafRoot);

  Scene badOverride;
  badOverride.format = SceneFormat::Json3d;
  SceneEntity inst;
  inst.id = StableId{1};
  inst.prefab = PrefabRef{"leaf",
                          {PrefabOverride{.target = "no-such-child",
                                          .component = "x",
                                          .property = "y",
                                          .value = json::JsonValue(int64_t{1})}}};
  badOverride.entities.push_back(inst);
  EXPECT_TRUE(ResolvePrefabs(badOverride, [&](std::string_view) -> ParseResult<Scene> {
                return leaf;
              }).hasError());
}

TEST(SceneTest, InstantiateSceneBuildsWorldAndHashesComponents) {
  const Scene scene = MakeSampleSvgScene();
  const ParseResult<World> worldRes = InstantiateScene(scene);
  ASSERT_FALSE(worldRes.hasError()) << worldRes.error();
  const World& world = worldRes.result();

  EXPECT_EQ(world.size(), 2u);
  const std::optional<Entity> hero = world.find(StableId{1});
  const std::optional<Entity> weapon = world.find(StableId{2});
  ASSERT_TRUE(hero.has_value());
  ASSERT_TRUE(weapon.has_value());
  EXPECT_EQ(world.parent(*weapon), hero);

  const auto* heroComps = world.registry().try_get<SceneComponents>(*hero);
  ASSERT_NE(heroComps, nullptr);
  EXPECT_EQ(heroComps->components.at("health").at("hp").toInt64(), 100);

  // World transforms are computed on instantiation.
  EXPECT_TRUE(world.worldFromLocal2D(*weapon).has_value());

  // Modifying a SceneComponents property changes stateHash().
  const uint64_t hashBefore = world.stateHash();
  Scene modified = scene;
  modified.entities[0].components["health"]["hp"] = json::JsonValue(int64_t{99});
  const ParseResult<World> worldMod = InstantiateScene(modified);
  ASSERT_FALSE(worldMod.hasError());
  EXPECT_NE(hashBefore, worldMod.result().stateHash());
}

}  // namespace donner::engine
