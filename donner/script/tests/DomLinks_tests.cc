#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>

#include "donner/script/DomBindings.h"
#include "donner/script/tests/DomBindingsTestUtils.h"

using testing::Eq;

namespace donner::script {
namespace {

/// Expressions with this document. The variables a and g are the elements with these ids.
class LinkExpressionTest : public DomBindingsTest,
                           public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    load(R"(<a id="a" rel="noopener x" type="text/html" hreflang="en" class="y"/><g id="g"/>)");
    ASSERT_THAT(run("const [a, g] = ['a', 'g'].map((id) => document.getElementById(id));"
                    "const newLink = () => document.createElementNS(a.namespaceURI, 'a');"
                    "const nameOfError = (f) => { try { f(); return 'none'; }"
                    "    catch (e) { return e.name; } };"),
                Eq(std::nullopt));
  }
};

TEST_P(LinkExpressionTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Class, LinkExpressionTest,
    testing::Values(
        ExpressionCase{"OfLinks",
                       "[a, newLink(), a.cloneNode()].map("
                       "    (e) => e instanceof SVGAElement && e instanceof SVGElement)",
                       "true,true,true"},
        ExpressionCase{"NotOfOtherElements", "[g instanceof SVGAElement, 'rel' in g]",
                       "false,false"},
        ExpressionCase{"SameObject", "a === document.getElementById('a')", "true"},
        ExpressionCase{"CannotBeConstructed", "nameOfError(() => new SVGAElement())", "TypeError"},
        ExpressionCase{
            "FunctionsNeedALink",
            "['rel', 'relList', 'type'].map((name) => {"
            "  const {get, set} ="
            "      Object.getOwnPropertyDescriptor(SVGAElement.prototype, name);"
            "  return [g, {}, a.relList].map((e) =>"
            "      nameOfError(() => get.call(e)) + nameOfError(() => set.call(e, 'x')));"
            "}).flat().every((names) => names === 'TypeErrorTypeError')",
            "true"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    ReflectedAttributes, LinkExpressionTest,
    testing::Values(
        ExpressionCase{"Get", "[a.rel, a.type, a.hreflang]", "noopener x,text/html,en"},
        ExpressionCase{"GetMissing", "(e => [typeof e.rel, e.rel, e.type, e.hreflang])(newLink())",
                       "string,,,"},
        ExpressionCase{"Set",
                       "(a.rel = ' p ', a.type = null, a.hreflang = 1,"
                       " ['rel', 'type', 'hreflang'].map((name) => a.getAttribute(name)))",
                       " p ,null,1"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    RelList, LinkExpressionTest,
    testing::Values(
        ExpressionCase{"SameObject", "a.relList === a.relList", "true"},
        ExpressionCase{"IsNotTheClassList",
                       "[a.relList === a.classList, a.relList instanceof DOMTokenList,"
                       " a.relList, a.classList]",
                       "false,true,noopener x,y"},
        ExpressionCase{"Items", "[a.relList.length, a.relList[0], a.relList.item(1), a.relList[2]]",
                       "2,noopener,x,"},
        ExpressionCase{"Change",
                       "(a.relList.add('p', 'q'), a.relList.remove('x'), a.relList.toggle('p'),"
                       " a.relList.replace('noopener', 'r'), [a.rel, a.getAttribute('class')])",
                       "r q,y"},
        ExpressionCase{"Assign", "(a.relList = 'p  q', a.relList.value + a.relList.length)",
                       "p  q2"},
        ExpressionCase{"SetValue", "(a.relList.value = 'p', a.rel)", "p"},
        ExpressionCase{"Supports",
                       "['noreferrer', 'NoOpener', 'opener', 'nofollow', ''].map("
                       "    (name) => a.relList.supports(name))",
                       "true,true,true,false,false"}),
    CaseName);

}  // namespace
}  // namespace donner::script
