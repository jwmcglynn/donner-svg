#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>

#include "donner/script/tests/DomBindingsTestUtils.h"
#include "donner/svg/DocumentState.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGSVGElement.h"

using testing::Eq;
using testing::Field;
using testing::HasSubstr;
using testing::Optional;

namespace donner::script {
namespace {

/// Tests for removed elements. Each has a tree with three elements in the variable `tree`.
class DomLifetimeTest : public DomBindingsTest {
protected:
  void SetUp() override {
    load(R"(<g id="a"><g id="b"><rect id="c"/></g></g>)");
    ASSERT_THAT(run("var [a, b, c] = ['a', 'b', 'c'].map((id) => document.getElementById(id));"
                    "a.remove();"),
                Eq(std::nullopt));
    bindings->collectRemovedElements();
    ASSERT_THAT(bindings->elementObjectCount(), Eq(3u));
    ASSERT_THAT(document->elementCount(), Eq(4u));
  }
};

TEST_F(DomLifetimeTest, TreeIsFreedWhenNoVariableHasIt) {
  EXPECT_THAT(run("a = b = c = null"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(bindings->elementObjectCount(), Eq(0u));
  EXPECT_THAT(document->elementCount(), Eq(1u));
}

/// A script reaches the whole tree from any of its elements, and finds its properties again.
TEST_F(DomLifetimeTest, OneVariableKeepsTheWholeTree) {
  EXPECT_THAT(run("a.data = 'kept'; a = b = null"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(4u));
  EXPECT_THAT(evaluate("c.parentNode.parentNode.data"), Eq("kept"));

  EXPECT_THAT(run("c = null"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(1u));
}

TEST_F(DomLifetimeTest, ElementInCppKeepsTheWholeTree) {
  std::optional<svg::SVGElement> element = document->svgElement();
  EXPECT_THAT(run("document.documentElement.appendChild(a)"), Eq(std::nullopt));
  element = document->getElementById("c");
  EXPECT_THAT(run("a.data = 'kept'; a.remove(); a = b = c = null"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(4u));

  document->svgElement().appendChild(element->parentElement()->parentElement().value());
  EXPECT_THAT(evaluate("document.getElementById('a').data"), Eq("kept"));
}

TEST_F(DomLifetimeTest, PropertiesThatReferToTheTreeDoNotKeepIt) {
  EXPECT_THAT(run("a.self = a; c.other = a.classList; c.list = [a, b, c]; b.style.x = b.style; a = "
                  "b = c = null"),
              Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(1u));
}

TEST_F(DomLifetimeTest, ClassListKeepsItsElement) {
  EXPECT_THAT(run("var list = c.classList; a = b = c = null"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(run("list.add('x')"), Eq(std::nullopt));
  EXPECT_THAT(document->elementCount(), Eq(4u));
}

TEST_F(DomLifetimeTest, StyleKeepsItsElement) {
  EXPECT_THAT(run("var style = c.style; a = b = c = null"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(run("style.fill = 'red'"), Eq(std::nullopt));
  EXPECT_THAT(document->elementCount(), Eq(4u));
}

TEST_F(DomLifetimeTest, DeletingTheBindingsFreesRemovedTrees) {
  bindings.reset();
  EXPECT_THAT(document->elementCount(), Eq(1u));
}

TEST_F(DomLifetimeTest, LimitFreesRemovedTrees) {
  EXPECT_THAT(run("for (;;);"), IsError(ScriptErrorType::TimeLimit));
  EXPECT_THAT(document->elementCount(), Eq(1u));
}

TEST_F(DomLifetimeTest, BindingsDoNotKeepTheDocument) {
  const std::weak_ptr<svg::DocumentState> state = document->handle();
  document.reset();
  EXPECT_TRUE(state.expired());
  EXPECT_THAT(run("a.id"), Optional(Field("message", &ScriptError::message,
                                          HasSubstr("The document was deleted"))));
  bindings->collectRemovedElements();
}

TEST_F(DomLifetimeTest, ListenersInGlobalVariablesDoNotKeepTheDocument) {
  EXPECT_THAT(run("var kept = document.documentElement; var listener = () => [kept, a];"
                  "kept.addEventListener('x', listener); a.addEventListener('x', listener);"
                  "document.addEventListener('x', listener); setInterval(listener, 1);"),
              Eq(std::nullopt));
  const std::weak_ptr<svg::DocumentState> state = document->handle();
  document.reset();
  EXPECT_TRUE(state.expired());
  bindings.reset();
}

/// The document still has the C++ part of the listeners after the engine ended.
TEST_F(DomLifetimeTest, ListenersAreDestroyedAfterTheEngine) {
  EXPECT_THAT(run("var count = 0; document.documentElement.addEventListener('x', () => ++count);"
                  "document.documentElement.addEventListener('x', () => { for (;;); });"),
              Eq(std::nullopt));
  svg::DomEvent first("x");
  EXPECT_TRUE(document->svgElement().dispatchEvent(first).has_value());
  EXPECT_THAT(run("count"), IsError(ScriptErrorType::Stopped));

  svg::DomEvent second("x");
  EXPECT_TRUE(document->svgElement().dispatchEvent(second).has_value());
  bindings.reset();
  svg::DomEvent third("x");
  EXPECT_TRUE(document->svgElement().dispatchEvent(third).has_value());
  document.reset();
}

TEST_F(DomLifetimeTest, LastHandleOfTheDocumentIsReleasedInACallback) {
  const std::weak_ptr<svg::DocumentState> state = document->handle();
  EXPECT_THAT(
      run("var count = 0; const root = document.documentElement;"
          "setTimeout(() => root.dispatchEvent(new Event('release')), 0);"
          "setTimeout(() => { count += document.documentElement === root ? 1 : 100; }, 0);"),
      Eq(std::nullopt));
  document->svgElement().addEventListener("release", [this](svg::DomEvent&) { document.reset(); });
  EXPECT_THAT(run("root.addEventListener('release', () => ++count)"), Eq(std::nullopt));

  EXPECT_THAT(bindings->setTime(std::chrono::seconds(1)), Eq(std::nullopt));
  EXPECT_THAT(evaluate("count"), Eq("2"));
  EXPECT_TRUE(state.expired());
}

}  // namespace
}  // namespace donner::script
