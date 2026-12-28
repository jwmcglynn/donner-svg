#include "donner/base/xml/XMLDocument.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <memory>

#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/components/TreeMutationContext.h"

namespace donner::xml {
namespace {

TEST(XMLDocumentTest, DefaultDocumentHasRootAndTreeLimits) {
  XMLDocument doc;
  EXPECT_EQ(doc.root().type(), XMLNode::Type::Document);
  EXPECT_FALSE(doc.declaresDoctypeInternalSubset());
  doc.setSourceEditTreeLimits(10, 5);
  EXPECT_EQ(doc.remainingSourceEditTreeNodeBudget(), 10u);

  XMLNode child = XMLNode::CreateElementNode(doc, "rect");
  doc.root().appendChild(child);
  EXPECT_EQ(doc.remainingSourceEditTreeNodeBudget(), 9u);
}

TEST(XMLDocumentTest, CreateFromRegistryWrapsExistingDocument) {
  XMLDocument doc;
  XMLDocument wrapped = XMLDocument::CreateFromRegistry(doc.sharedRegistry());
  EXPECT_EQ(wrapped.rootEntityHandle().entity(), doc.rootEntityHandle().entity());
}

TEST(XMLDocumentTest, CreateFromRegistryInstallsMissingTreeMutationContext) {
  XMLDocument original;
  XMLNode element = XMLNode::CreateElementNode(original, "svg");
  original.root().appendChild(element);
  original.registry().ctx().erase<donner::components::TreeMutationContext>();

  XMLDocument wrapped = XMLDocument::CreateFromRegistry(original.sharedRegistry());

  EXPECT_TRUE(wrapped.registry().ctx().contains<donner::components::TreeMutationContext>());
  EXPECT_THAT(wrapped.root().firstChild(), testing::Optional(testing::Eq(element)));
}

TEST(XMLDocumentTest, CreateFromRegistryNullRegistryAsserts) {
  EXPECT_DEATH({ XMLDocument::CreateFromRegistry(nullptr); }, "null registry");
}

TEST(XMLDocumentTest, CreateFromRegistryWithoutDocumentContextAsserts) {
  auto registry = std::make_shared<Registry>();
  EXPECT_DEATH({ XMLDocument::CreateFromRegistry(registry); }, "XMLDocumentContext");
}

TEST(XMLDocumentTest, DeclaresDoctypeInternalSubsetWhenParsed) {
  auto parsed = XMLParser::Parse("<!DOCTYPE svg [<!ENTITY x '1'>]><svg/>");
  ASSERT_FALSE(parsed.hasError());
  EXPECT_TRUE(parsed.result().declaresDoctypeInternalSubset());

  auto plain = XMLParser::Parse("<svg/>");
  ASSERT_FALSE(plain.hasError());
  EXPECT_FALSE(plain.result().declaresDoctypeInternalSubset());
}

TEST(XMLDocumentTest, DirectChangeCallbackReceivesInsertedNode) {
  XMLDocument doc;
  auto& context = doc.registry().ctx().get<donner::components::TreeMutationContext>();
  Entity inserted = entt::null;
  context.directChange = [&inserted](const std::function<void()>& change, EntityHandle node) {
    change();
    inserted = node.entity();
  };

  XMLNode root = XMLNode::CreateElementNode(doc, "svg");
  doc.root().appendChild(root);
  EXPECT_EQ(inserted, root.entityHandle().entity());
}

}  // namespace
}  // namespace donner::xml
