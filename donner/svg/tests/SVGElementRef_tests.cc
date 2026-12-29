#include "donner/svg/SVGElementRef.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "donner/svg/DocumentState.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGSVGElement.h"

using testing::ElementsAre;
using testing::Eq;
using testing::IsEmpty;
using testing::UnorderedElementsAre;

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
    parent.remove();
  }

  std::vector<std::vector<std::size_t>> removedTrees(
      const std::vector<const SVGElementRef*>& refs) const {
    return SVGElementRef::RemovedTreesKeptOnlyBy(*document, refs);
  }

  std::optional<SVGDocument> document = SVGDocument();
  std::optional<SVGElementRef> ref;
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

TEST_F(SVGElementRefTest, FindsRemovedTreesThatOnlyReferencesKeep) {
  const SVGElement attached = SVGRectElement::Create(*document);
  document->svgElement().appendChild(attached);
  const SVGElementRef attachedRef(attached);
  const SVGElementRef parentRef(ref->get(*document).parentElement().value());
  const SVGElementRef neverInserted(SVGGElement::Create(*document));
  EXPECT_THAT(removedTrees({&*ref, &attachedRef, &neverInserted, &parentRef}),
              UnorderedElementsAre(UnorderedElementsAre(0u, 3u), ElementsAre(2u)));
  EXPECT_THAT(removedTrees({&*ref, &neverInserted}), ElementsAre(ElementsAre(1u)))
      << "The parent has another reference";
}

TEST_F(SVGElementRefTest, AnElementKeepsItsRemovedTree) {
  EXPECT_THAT(removedTrees({&*ref}), ElementsAre(ElementsAre(0u)));
  const SVGElement parent = ref->get(*document).parentElement().value();
  EXPECT_THAT(removedTrees({&*ref}), IsEmpty());
}

TEST_F(SVGElementRefTest, TheDocumentKeepsATreeWithItsRootElement) {
  ref->get(*document).appendChild(document->svgElement());
  EXPECT_THAT(removedTrees({&*ref}), IsEmpty());
}

TEST_F(SVGElementRefTest, MovingDoesNotAddAReference) {
  SVGElementRef moved = std::move(*ref);
  EXPECT_THAT(removedTrees({&moved}), ElementsAre(ElementsAre(0u)));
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
