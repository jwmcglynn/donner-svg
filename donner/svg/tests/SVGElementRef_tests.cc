#include "donner/svg/SVGElementRef.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <utility>

#include "donner/svg/DocumentState.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGSVGElement.h"

using testing::Eq;

namespace donner::svg {
namespace {

/// Tests with a removed tree of two elements to which nothing else refers.
class SVGElementRefTest : public testing::Test {
protected:
  void SetUp() override {
    SVGElement parent = SVGGElement::Create(*document);
    SVGElement child = SVGRectElement::Create(*document);
    child.setId("child");
    ASSERT_TRUE(parent.appendChild(child).has_value());
    ASSERT_TRUE(document->svgElement().appendChild(parent).has_value());
    ref.emplace(child);
    root = parent.entity();
    parent.remove();
  }

  std::optional<SVGDocument> document = SVGDocument();
  std::optional<SVGElementRef> ref;
  Entity root = entt::null;
};

TEST_F(SVGElementRefTest, KeepsTheRemovedTree) {
  EXPECT_THAT(document->elementCount(), Eq(3u));
  EXPECT_THAT(ref->get(*document).id(), Eq("child"));
}

TEST_F(SVGElementRefTest, ReleaseFreesTheRemovedTree) {
  ref->release(*document);
  EXPECT_THAT(document->elementCount(), Eq(1u));
}

TEST_F(SVGElementRefTest, ReleaseKeepsATreeThatAnElementRefersTo) {
  std::optional<SVGElement> element = ref->get(*document);
  ref->release(*document);
  EXPECT_THAT(document->elementCount(), Eq(3u));
  element.reset();
  EXPECT_THAT(document->elementCount(), Eq(1u));
}

TEST_F(SVGElementRefTest, FindsTheRootOfTheRemovedTree) {
  EXPECT_THAT(ref->removedRoot(*document), Eq(root));

  document->svgElement().appendChild(ref->get(*document));
  EXPECT_TRUE(ref->removedRoot(*document) == entt::null);
}

TEST_F(SVGElementRefTest, NewElementIsItsOwnRoot) {
  const SVGElement element = SVGGElement::Create(*document);
  const SVGElementRef other(element);
  EXPECT_THAT(other.removedRoot(*document), Eq(element.entity()));
}

TEST_F(SVGElementRefTest, CountsAllHandlesInTheTree) {
  EXPECT_THAT(SVGElementRef::CountInTree(*document, root), Eq(1u));
  const SVGElement parent = ref->get(*document).parentElement().value();
  EXPECT_THAT(SVGElementRef::CountInTree(*document, root), Eq(2u));
}

TEST_F(SVGElementRefTest, MovingDoesNotChangeTheCount) {
  SVGElementRef moved = std::move(*ref);
  EXPECT_THAT(SVGElementRef::CountInTree(*document, root), Eq(1u));
  ref.reset();
  EXPECT_THAT(moved.get(*document).id(), Eq("child"));
}

TEST_F(SVGElementRefTest, DoesNotKeepTheDocument) {
  const std::weak_ptr<DocumentState> state = document->handle();
  document.reset();
  EXPECT_TRUE(state.expired());
  ref.reset();
}

}  // namespace
}  // namespace donner::svg
