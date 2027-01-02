#include "donner/engine/core/System.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <numbers>

#include "donner/engine/core/Math3d.h"

namespace donner::engine {

using testing::ElementsAre;

namespace {

class RecordingSystem : public System {
public:
  RecordingSystem(std::string name, std::vector<std::string>* log)
      : name_(std::move(name)), log_(log) {}

  std::string_view name() const override { return name_; }
  void attach(World&) override { log_->push_back("attach " + name_); }
  void step(World&, const StepContext& context) override {
    log_->push_back(name_ + " " + std::to_string(context.stepIndex));
  }

private:
  std::string name_;
  std::vector<std::string>* log_;
};

}  // namespace

TEST(SystemSchedulerTest, RunsInOrderThenInsertionOrder) {
  std::vector<std::string> log;
  SystemScheduler systems;
  EXPECT_TRUE(systems.add(std::make_unique<RecordingSystem>("late", &log), 200));
  EXPECT_TRUE(systems.add(std::make_unique<RecordingSystem>("early", &log), 100));
  EXPECT_TRUE(systems.add(std::make_unique<RecordingSystem>("late2", &log), 200));
  EXPECT_FALSE(systems.add(std::make_unique<RecordingSystem>("early", &log), 0));
  EXPECT_FALSE(systems.add(nullptr, 0));
  EXPECT_THAT(systems.runOrder(), ElementsAre("early", "late", "late2"));

  World world;
  InputState input;
  Rng rng(1);
  systems.attach(world);
  systems.step(world, StepContext{7, 1.0 / 60.0, &input, &rng});
  EXPECT_THAT(log, ElementsAre("attach early", "attach late", "attach late2", "early 7", "late 7",
                               "late2 7"));

  EXPECT_NE(systems.find("late"), nullptr);
  EXPECT_TRUE(systems.remove("late"));
  EXPECT_FALSE(systems.remove("late"));
  EXPECT_EQ(systems.find("late"), nullptr);
  EXPECT_THAT(systems.runOrder(), ElementsAre("early", "late2"));
}

TEST(Math3dTest, QuaternionRotatesLikeMatrix) {
  const Quaterniond q = Quaterniond::FromAxisAngle({0, 0, 1}, std::numbers::pi / 2);
  const Vector3d v = q.rotate({1, 0, 0});
  EXPECT_NEAR(v.x, 0.0, 1e-12);
  EXPECT_NEAR(v.y, 1.0, 1e-12);
  const Vector3d m = Matrix4d::Rotate(q).transformVector({1, 0, 0});
  EXPECT_NEAR(m.x, 0.0, 1e-12);
  EXPECT_NEAR(m.y, 1.0, 1e-12);

  const Quaterniond twice = q * q;
  const Vector3d w = twice.rotate({1, 0, 0});
  EXPECT_NEAR(w.x, -1.0, 1e-12);
  EXPECT_EQ(Quaterniond::FromAxisAngle({0, 0, 0}, 1.0), Quaterniond::Identity());
}

TEST(Math3dTest, CompositionIsLeftFirst) {
  const Matrix4d scaleThenMove = Matrix4d::Scale({2, 2, 2}) * Matrix4d::Translate({1, 0, 0});
  EXPECT_EQ(scaleThenMove.transformPosition({1, 0, 0}), (Vector3d{3, 0, 0}));
  const Matrix4d moveThenScale = Matrix4d::Translate({1, 0, 0}) * Matrix4d::Scale({2, 2, 2});
  EXPECT_EQ(moveThenScale.transformPosition({1, 0, 0}), (Vector3d{4, 0, 0}));
}

TEST(Math3dTest, ColumnMajorFloats) {
  const std::array<float, 16> f = Matrix4d::Translate({1, 2, 3}).toColumnMajorFloats();
  EXPECT_EQ(f[12], 1.0f);
  EXPECT_EQ(f[13], 2.0f);
  EXPECT_EQ(f[14], 3.0f);
  EXPECT_EQ(f[15], 1.0f);
}

TEST(Math3dTest, VectorBasics) {
  const Vector3d a{1, 0, 0};
  const Vector3d b{0, 1, 0};
  EXPECT_EQ(a.cross(b), (Vector3d{0, 0, 1}));
  EXPECT_EQ(a.dot(b), 0.0);
  EXPECT_EQ((Vector3d{3, 4, 0}).length(), 5.0);
  EXPECT_EQ(Vector3d::Zero().normalized(), Vector3d::Zero());
}

}  // namespace donner::engine
