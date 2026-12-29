#include "donner/base/xml/components/TreeObserver.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLValueComponent.h"

namespace donner::components {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Optional;
using testing::SizeIs;

class RecordingObserver : public TreeObserver {
public:
  Expected<void, DomError> check(std::vector<TreeChange>& group) override {
    ++checkCalls;
    lastCheckCount = group.size();
    if (refuseWith.has_value()) {
      return Unexpected(*refuseWith);
    }
    if (extraChange.has_value()) {
      group.push_back(*extraChange);
      extraChange.reset();
    }
    return {};
  }

  void commit() override { ++commitCalls; }

  int checkCalls = 0;
  int commitCalls = 0;
  std::size_t lastCheckCount = 0;
  std::optional<DomError> refuseWith;
  std::optional<TreeChange> extraChange;
};

struct TestTreeFixture {
  Registry registry;
  EntityHandle root;
  EntityHandle svg;
  std::shared_ptr<RecordingObserver> ownedObserver = std::make_shared<RecordingObserver>();
  RecordingObserver& observer = *ownedObserver;
  int revisionBumps = 0;
  std::vector<std::string> appliedAttributes;

  TestTreeFixture() {
    auto& ctx = registry.ctx().emplace<TreeMutationContext>();
    ctx.observer = ownedObserver;
    ctx.modelHooks.applyAttribute = [this](EntityHandle, const xml::XMLQualifiedNameRef& name,
                                           bool removed, bool) {
      appliedAttributes.push_back((removed ? "-" : "+") + name.toString());
    };
    ctx.modelHooks.bumpRevision = [this](EntityHandle) { ++revisionBumps; };

    root = EntityHandle(registry, registry.create());
    root.emplace<TreeComponent>(xml::XMLQualifiedNameRef("#document"));
    svg = EntityHandle(registry, registry.create());
    svg.emplace<TreeComponent>(xml::XMLQualifiedNameRef("svg"));
    root.get<TreeComponent>().appendChild(registry, svg.entity());
  }

  EntityHandle makeElement(std::string_view tag) {
    EntityHandle el(registry, registry.create());
    el.emplace<TreeComponent>(xml::XMLQualifiedNameRef(tag));
    return el;
  }
};

TEST(TreeObserverTest, ExecutesAllSixChangeKindsAndCommitsOnce) {
  TestTreeFixture f;
  EntityHandle rect = f.makeElement("rect");
  EntityHandle groupEl = f.makeElement("g");
  EntityHandle text = f.makeElement("#text");

  std::vector<TreeChange> group{
      TreeChange::InsertNode(f.svg, rect),
      TreeChange::SetAttribute(rect, "width", "10"),
      TreeChange::SetAttribute(rect, "height", "20"),
      TreeChange::RemoveAttribute(rect, "height"),
      TreeChange::InsertNode(rect, text),
      TreeChange::ReplaceText(text, "hello"),
      TreeChange::ReplaceElementKeepingChildren(rect, groupEl),
  };

  const auto result = ExecuteTreeChanges(f.registry, group);
  ASSERT_TRUE(result.has_value()) << result.error();
  EXPECT_THAT(f.observer.checkCalls, Eq(1));
  EXPECT_THAT(f.observer.commitCalls, Eq(1));
  EXPECT_THAT(f.revisionBumps, Eq(1));
  EXPECT_THAT(f.svg.get<TreeComponent>().firstChild(), Eq(groupEl.entity()));
  EXPECT_THAT(groupEl.get<TreeComponent>().firstChild(), Eq(text.entity()));
  EXPECT_THAT(text.get<xml::components::XMLValueComponent>().value, Eq(RcString("hello")));
  EXPECT_THAT(f.appliedAttributes, testing::ElementsAre("+width", "+height", "-height"));
}

TEST(TreeObserverTest, RefusedCheckLeavesTreeAttributesAndRevisionUnchanged) {
  TestTreeFixture f;
  EntityHandle rect = f.makeElement("rect");
  f.svg.get<TreeComponent>().appendChild(f.registry, rect.entity());
  rect.emplace<AttributesComponent>().setAttribute(f.registry, "width", RcString("5"));

  f.observer.refuseWith = DomError{DomErrorType::OperationError, "draft overlap"};

  std::vector<TreeChange> group{
      TreeChange::SetAttribute(rect, "width", "99"),
      TreeChange::RemoveNode(f.svg, rect),
  };

  const auto result = ExecuteTreeChanges(f.registry, group);
  ASSERT_FALSE(result.has_value());
  EXPECT_THAT(result.error().type, Eq(DomErrorType::OperationError));
  EXPECT_THAT(f.observer.checkCalls, Eq(1));
  EXPECT_THAT(f.observer.commitCalls, Eq(0));
  EXPECT_THAT(f.revisionBumps, Eq(0));
  EXPECT_THAT(rect.get<AttributesComponent>().getAttribute("width"), Optional(Eq(RcString("5"))));
  EXPECT_THAT(f.svg.get<TreeComponent>().firstChild(), Eq(rect.entity()));
}

TEST(TreeObserverTest, RejectsInvalidNamesCyclesAndWrongParentBeforeCheck) {
  TestTreeFixture f;
  EntityHandle rect = f.makeElement("rect");
  EntityHandle other = f.makeElement("circle");
  f.svg.get<TreeComponent>().appendChild(f.registry, rect.entity());

  {
    std::vector<TreeChange> badName{TreeChange::SetAttribute(rect, "a b", "1")};
    const auto res = ExecuteTreeChanges(f.registry, badName);
    ASSERT_FALSE(res.has_value());
    EXPECT_THAT(res.error().type, Eq(DomErrorType::InvalidCharacterError));
  }
  {
    std::vector<TreeChange> cycle{TreeChange::InsertNode(rect, f.svg)};
    const auto res = ExecuteTreeChanges(f.registry, cycle);
    ASSERT_FALSE(res.has_value());
    EXPECT_THAT(res.error().type, Eq(DomErrorType::HierarchyRequestError));
  }
  {
    std::vector<TreeChange> wrongParent{TreeChange::RemoveNode(f.svg, other)};
    const auto res = ExecuteTreeChanges(f.registry, wrongParent);
    ASSERT_FALSE(res.has_value());
    EXPECT_THAT(res.error().type, Eq(DomErrorType::NotFoundError));
  }
  EXPECT_THAT(f.observer.checkCalls, Eq(0));
  EXPECT_THAT(f.observer.commitCalls, Eq(0));
}

TEST(TreeObserverTest, ObserverAppendedChangeIsRevalidatedAndApplied) {
  TestTreeFixture f;
  EntityHandle rect = f.makeElement("rect");
  f.observer.extraChange = TreeChange::SetAttribute(rect, "data-extra", "yes");

  std::vector<TreeChange> group{TreeChange::InsertNode(f.svg, rect)};
  const auto result = ExecuteTreeChanges(f.registry, group);
  ASSERT_TRUE(result.has_value()) << result.error();
  EXPECT_THAT(group, SizeIs(2));
  EXPECT_THAT(rect.get<AttributesComponent>().getAttribute("data-extra"),
              Optional(Eq(RcString("yes"))));
  EXPECT_THAT(f.observer.commitCalls, Eq(1));
  EXPECT_THAT(f.appliedAttributes, testing::ElementsAre("+data-extra"));
}

/// The contents of an element are read from all of its children, so one read for each removed child
/// would take quadratic time.
TEST(TreeObserverTest, Issue3412_ReadsTheContentsOfAParentOncePerGroup) {
  for (const int count : {10, 40}) {
    SCOPED_TRACE(count);
    TestTreeFixture f;
    int svgReads = 0;
    bool hadChildren = true;
    f.registry.ctx().get<TreeMutationContext>().modelHooks.applyContents =
        [&](EntityHandle element) {
          if (element == f.svg) {
            ++svgReads;
            hadChildren = f.svg.get<TreeComponent>().firstChild() != entt::null;
          }
        };
    std::vector<TreeChange> group;
    for (int i = 0; i < count; ++i) {
      const EntityHandle child = f.makeElement("rect");
      f.svg.get<TreeComponent>().appendChild(f.registry, child.entity());
      group.push_back(TreeChange::RemoveNode(f.svg, child));
    }

    const auto result = ExecuteTreeChanges(f.registry, group);
    ASSERT_TRUE(result.has_value()) << result.error();
    EXPECT_THAT(svgReads, Eq(1));
    EXPECT_FALSE(hadChildren) << "the contents are read after the last change";
  }
}

TEST(TreeObserverTest, EmptyGroupIsNoop) {
  TestTreeFixture f;
  std::vector<TreeChange> group;
  const auto result = ExecuteTreeChanges(f.registry, group);
  ASSERT_TRUE(result.has_value());
  EXPECT_THAT(f.observer.checkCalls, Eq(0));
  EXPECT_THAT(f.observer.commitCalls, Eq(0));
  EXPECT_THAT(f.revisionBumps, Eq(0));
  EXPECT_THAT(f.appliedAttributes, IsEmpty());
}

}  // namespace
}  // namespace donner::components
