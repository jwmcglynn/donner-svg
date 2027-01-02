#include "donner/engine/core/World.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <numbers>

namespace donner::engine {

using testing::ElementsAre;

namespace {

struct Health {
  int value = 0;
};

}  // namespace

TEST(WorldTest, CreateAssignsIncreasingStableIds) {
  World world;
  const Entity a = *world.create("a");
  const Entity b = *world.create("b");
  EXPECT_EQ(world.id(a), StableId{1});
  EXPECT_EQ(world.id(b), StableId{2});
  EXPECT_EQ(world.name(a), "a");
  EXPECT_EQ(world.find(StableId{2}), b);
  EXPECT_EQ(world.findByName("a"), a);
  EXPECT_EQ(world.findByName("missing"), std::nullopt);
  EXPECT_EQ(world.size(), 2u);
}

TEST(WorldTest, IdsAreNotReusedAfterDestroy) {
  World world;
  const Entity a = *world.create();
  world.destroy(a);
  EXPECT_FALSE(world.valid(a));
  const Entity b = *world.create();
  EXPECT_EQ(world.id(b), StableId{2});
  EXPECT_EQ(world.find(StableId{1}), std::nullopt);
}

TEST(WorldTest, CreateWithIdRefusesTakenAndInvalidIds) {
  World world;
  ASSERT_TRUE(world.createWithId(StableId{10}, "ten").has_value());
  EXPECT_FALSE(world.createWithId(StableId{10}).has_value());
  EXPECT_FALSE(world.createWithId(StableId{0}).has_value());
  EXPECT_EQ(world.nextId(), StableId{11});
  EXPECT_EQ(world.id(*world.create()), StableId{11});
}

TEST(WorldTest, DestroyRemovesSubtree) {
  World world;
  const Entity root = *world.create("root");
  const Entity child = *world.create("child", root);
  const Entity grandchild = *world.create("grandchild", child);
  const Entity other = *world.create("other", root);
  world.destroy(child);
  EXPECT_FALSE(world.valid(child));
  EXPECT_FALSE(world.valid(grandchild));
  EXPECT_THAT(world.children(root), ElementsAre(other));
  EXPECT_EQ(world.size(), 2u);
}

TEST(WorldTest, SetParentRefusesCycles) {
  World world;
  const Entity a = *world.create("a");
  const Entity b = *world.create("b", a);
  const Entity c = *world.create("c", b);
  EXPECT_FALSE(world.setParent(a, c));
  EXPECT_FALSE(world.setParent(a, a));
  EXPECT_TRUE(world.setParent(c, a));
  EXPECT_THAT(world.children(a), ElementsAre(b, c));
  EXPECT_TRUE(world.children(b).empty());
  EXPECT_TRUE(world.setParent(c, std::nullopt));
  EXPECT_EQ(world.parent(c), std::nullopt);
  EXPECT_THAT(world.roots(), ElementsAre(a, c));
}

TEST(WorldTest, DepthLimit) {
  World world;
  Entity last = *world.create();
  for (size_t i = 1; i < World::kMaxDepth; ++i) {
    last = *world.create({}, last);
  }
  EXPECT_FALSE(world.create({}, last).has_value());
}

TEST(WorldTest, InvalidEntitiesAreHarmless) {
  World world;
  const Entity gone = *world.create();
  world.destroy(gone);
  world.destroy(gone);
  EXPECT_EQ(world.name(gone), "");
  EXPECT_FALSE(world.id(gone).isValid());
  EXPECT_TRUE(world.children(gone).empty());
  EXPECT_FALSE(world.setParent(gone, std::nullopt));
  EXPECT_FALSE(world.create("x", gone).has_value());
}

TEST(WorldTest, Transforms2DCompose) {
  World world;
  const Entity parent = *world.create("parent");
  world.registry().emplace<Transform2D>(
      parent, Transform2D{.position = Vector2d(10, 0), .rotationRadians = std::numbers::pi / 2});
  const Entity child = *world.create("child", parent);
  world.registry().emplace<Transform2D>(child, Transform2D{.position = Vector2d(5, 0)});
  const Entity group = *world.create("group", child);
  world.updateTransforms();

  const Vector2d p = world.worldFromLocal2D(child)->transformPosition(Vector2d(1, 0));
  // Rotated a quarter turn around the parent at (10, 0): local (6, 0) lands at (10, 6).
  EXPECT_NEAR(p.x, 10.0, 1e-9);
  EXPECT_NEAR(p.y, 6.0, 1e-9);

  // An entity without its own transform takes its parent's.
  const Vector2d q = world.worldFromLocal2D(group)->transformPosition(Vector2d(1, 0));
  EXPECT_NEAR(q.x, 10.0, 1e-9);
  EXPECT_NEAR(q.y, 6.0, 1e-9);

  const Vector3d p3 = world.worldFromLocal3D(child)->transformPosition(Vector3d{1, 0, 0});
  EXPECT_NEAR(p3.x, 10.0, 1e-9);
  EXPECT_NEAR(p3.y, 6.0, 1e-9);
}

TEST(WorldTest, Transforms3DCompose) {
  World world;
  const Entity parent = *world.create();
  world.registry().emplace<Transform3D>(
      parent, Transform3D{.position = {0, 0, 5},
                          .rotation = Quaterniond::FromAxisAngle({0, 1, 0}, std::numbers::pi / 2),
                          .scale = {2, 2, 2}});
  const Entity child = *world.create({}, parent);
  world.registry().emplace<Transform3D>(child, Transform3D{.position = {1, 0, 0}});
  const Entity flat = *world.create({}, child);
  world.registry().emplace<Transform2D>(flat, Transform2D{.position = Vector2d(0, 1)});
  world.updateTransforms();

  // Child origin: (1, 0, 0) scaled to (2, 0, 0), rotated about +y to (0, 0, -2), moved by z+5.
  const Vector3d origin = world.worldFromLocal3D(child)->transformPosition({0, 0, 0});
  EXPECT_NEAR(origin.x, 0.0, 1e-9);
  EXPECT_NEAR(origin.y, 0.0, 1e-9);
  EXPECT_NEAR(origin.z, 3.0, 1e-9);

  // A 2D child of a 3D parent has a 3D world transform only.
  EXPECT_FALSE(world.worldFromLocal2D(flat).has_value());
  const Vector3d flatOrigin = world.worldFromLocal3D(flat)->transformPosition({0, 0, 0});
  EXPECT_NEAR(flatOrigin.y, 2.0, 1e-9);
  EXPECT_NEAR(flatOrigin.z, 3.0, 1e-9);
}

TEST(WorldTest, StateHashCoversTreeTransformsAndRegisteredComponents) {
  auto build = [](int health, double x) {
    World world;
    world.registerHashedComponent<Health>(
        "health", [](const Health& h, StateHasher& hasher) { hasher.addSigned(h.value); });
    const Entity a = *world.create("a");
    world.registry().emplace<Health>(a, Health{health});
    world.registry().emplace<Transform2D>(a, Transform2D{.position = Vector2d(x, 0)});
    world.create("b", a);
    return world.stateHash();
  };
  EXPECT_EQ(build(3, 1.0), build(3, 1.0));
  EXPECT_NE(build(3, 1.0), build(4, 1.0));
  EXPECT_NE(build(3, 1.0), build(3, 1.5));

  World plain;
  plain.create("a");
  World renamed;
  renamed.create("z");
  EXPECT_NE(plain.stateHash(), renamed.stateHash());
}

TEST(WorldTest, StateHashIsReproducible) {
  World world;
  const Entity a = *world.create("a");
  world.registry().emplace<Transform2D>(a, Transform2D{.position = Vector2d(1.5, -2)});
  EXPECT_EQ(world.stateHash(), world.stateHash());
  const uint64_t hash = world.stateHash();
  World again;
  const Entity b = *again.create("a");
  again.registry().emplace<Transform2D>(b, Transform2D{.position = Vector2d(1.5, -2)});
  EXPECT_EQ(again.stateHash(), hash);
}

TEST(WorldTest, MoveKeepsEntities) {
  World world;
  world.create("a");
  World moved = std::move(world);
  EXPECT_EQ(moved.size(), 1u);
  EXPECT_TRUE(moved.findByName("a").has_value());
}

}  // namespace donner::engine
