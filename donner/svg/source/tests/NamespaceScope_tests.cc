#include "donner/svg/source/NamespaceScope.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsFalse;
using testing::IsTrue;
using testing::Optional;

class NamespaceScopeTest : public testing::Test {
protected:
  SourceView view_ =
      OpenView(InSvg("<g id=\"outer\" xmlns:a=\"1\" xmlns:b=\"2\"><rect id=\"r\"/>"
                     "<g id=\"same\"/><g id=\"inner\" xmlns:a=\"3\"/>"
                     "<g id=\"again\" xmlns:a=\"1\"/><g id=\"more\" xmlns:c=\"4\"/>"
                     "<g id=\"default\" xmlns=\"5\"/></g>"));
  Registry& registry_ = view_.document().registry();

  std::shared_ptr<const NamespaceScope> scopeOf(std::string_view selector) {
    return NamespaceScopeOf(registry_, element(selector).entityHandle().entity());
  }

  SVGElement element(std::string_view selector) {
    return view_.document().querySelector(selector).value();
  }
};

TEST_F(NamespaceScopeTest, FindsTheInnermostDeclaration) {
  const std::shared_ptr<const NamespaceScope> inner = scopeOf("#inner");
  EXPECT_THAT(FindNamespace(inner.get(), "a"), Optional(Eq("3")));
  EXPECT_THAT(FindNamespace(inner.get(), "b"), Optional(Eq("2")));
  EXPECT_THAT(FindNamespace(inner.get(), "c"), Eq(std::nullopt));
  EXPECT_THAT(DefaultNamespaceIn(inner.get()), Eq("http://www.w3.org/2000/svg"));
  EXPECT_THAT(DefaultNamespaceIn(nullptr), Eq(""));
}

TEST_F(NamespaceScopeTest, ElementsWithoutDeclarationsShareTheScopeUntilItChanges) {
  const std::shared_ptr<const NamespaceScope> before = scopeOf("#r");
  EXPECT_THAT(scopeOf("#same"), Eq(before));

  EXPECT_THAT(element("#outer").setAttribute(xml::XMLQualifiedNameRef("xmlns", "b"), "6"),
              Succeeds());

  EXPECT_THAT(FindNamespace(before.get(), "b"), Optional(Eq("2")));
  EXPECT_THAT(FindNamespace(scopeOf("#r").get(), "b"), Optional(Eq("6")));
  EXPECT_THAT(scopeOf("#same"), Eq(scopeOf("#r")));
}

TEST_F(NamespaceScopeTest, ComparesOnlyWhatTheTextUses) {
  const auto isSame = [this](std::string_view used, std::string_view scope) {
    return HasSameNamespaces(scopeOf(used).get(), scopeOf(scope).get());
  };
  EXPECT_THAT(isSame("#r", "#same"), IsTrue());
  EXPECT_THAT(isSame("#r", "#again"), IsTrue());
  EXPECT_THAT(isSame("#r", "#more"), IsTrue());
  EXPECT_THAT(isSame("#more", "#r"), IsFalse());
  EXPECT_THAT(isSame("#r", "#inner"), IsFalse());
  EXPECT_THAT(isSame("#inner", "#r"), IsFalse());
  EXPECT_THAT(isSame("#r", "#default"), IsFalse());
  EXPECT_THAT(HasSameNamespaces(nullptr, nullptr), IsTrue());
}

}  // namespace
}  // namespace donner::svg::source
