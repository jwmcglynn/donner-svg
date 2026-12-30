#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <utility>

#include "donner/script/DomBindings.h"
#include "donner/script/tests/DomBindingsTestUtils.h"

using testing::Eq;

namespace donner::script {
namespace {

/// Expressions with the class `URL`. The variable u is an object.
class UrlExpressionTest : public DomBindingsTest,
                          public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    load("");
    ASSERT_THAT(run("const u = new URL('../b?q#f', 'https://user:pass@example.org:8080/dir/a');"
                    "const nameOfError = (f) => { try { f(); return 'none'; }"
                    "    catch (e) { return e.name; } };"),
                Eq(std::nullopt));
  }
};

TEST_P(UrlExpressionTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Create, UrlExpressionTest,
    testing::Values(
        ExpressionCase{"Href", "u.href", "https://user:pass@example.org:8080/b?q#f"},
        ExpressionCase{"WithoutBase", "new URL('HTTP://H:80').href", "http://h/"},
        ExpressionCase{"UndefinedBase", "new URL('http://h/', undefined).href", "http://h/"},
        ExpressionCase{"NullBase", "nameOfError(() => new URL('http://h/', null))", "TypeError"},
        ExpressionCase{"ObjectAsBase", "new URL('c', u).pathname", "/c"},
        ExpressionCase{"NotValid",
                       "[['a'], [''], ['http://a b'], ['a', 'b'], ['http://h/', 'b'], []].map("
                       "    (list) => nameOfError(() => new URL(...list)))",
                       "TypeError,TypeError,TypeError,TypeError,TypeError,TypeError"},
        ExpressionCase{"NeedsNew", "nameOfError(() => URL('http://h/'))", "TypeError"},
        ExpressionCase{"ArgumentThatThrows",
                       "nameOfError(() => new URL({ toString() { throw new RangeError(); } }))",
                       "RangeError"},
        ExpressionCase{"DerivedClass",
                       "(() => { class Child extends URL { get twice() { return this.port * 2; } }"
                       "  const child = new Child('http://h:4/');"
                       "  return [child instanceof URL, child.twice]; })()",
                       "true,8"},
        ExpressionCase{"PrototypeThatIsNoObject",
                       "[1, null, undefined].map((prototype) => {"
                       "  const f = function() {}; f.prototype = prototype;"
                       "  const url = Reflect.construct(URL, ['http://h/'], f);"
                       "  return Object.getPrototypeOf(url) === URL.prototype && url.host; })",
                       "h,h,h"},
        ExpressionCase{"LoneSurrogate", "new URL('http://h/\\ud800').pathname", "/%EF%BF%BD"},
        ExpressionCase{"Parse",
                       "[URL.parse('b', 'http://h/a').href, URL.parse('b') === null,"
                       " URL.parse('http://h/') instanceof URL]",
                       "http://h/b,true,true"},
        ExpressionCase{"CanParse",
                       "[URL.canParse('b', 'http://h/a'), URL.canParse('b'),"
                       " URL.canParse('http://h/', 'b')]",
                       "true,false,false"},
        ExpressionCase{"StaticFunctionsNeedAnArgument",
                       "[URL.parse, URL.canParse].map((f) => nameOfError(f))",
                       "TypeError,TypeError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Parts, UrlExpressionTest,
    testing::Values(
        ExpressionCase{"Get",
                       "[u.origin, u.protocol, u.username, u.password, u.host, u.hostname, u.port,"
                       " u.pathname, u.search, u.hash].join('|')",
                       "https://example.org:8080|https:|user|pass|example.org:8080|example.org|"
                       "8080|/b|?q|#f"},
        ExpressionCase{"Set",
                       "(u.protocol = 'http', u.username = 'u', u.password = 'p', u.host = 'h:1',"
                       " u.hostname = 'i', u.port = 2, u.pathname = 'x', u.search = 'y',"
                       " u.hash = 'z', u.href)",
                       "http://u:p@i:2/x?y#z"},
        ExpressionCase{"SetHref", "(u.href = 'http://h/a/..', u.href)", "http://h/"},
        ExpressionCase{"SetHrefThatIsNotValid",
                       "nameOfError(() => { u.href = 'a'; }) + new URL(u).port", "TypeError8080"},
        ExpressionCase{"PartThatTheUrlCannotHave",
                       "(() => { const data = new URL('data:a'); data.host = 'h'; data.port = 1;"
                       "  data.pathname = 'b'; return data; })()",
                       "data:a"},
        ExpressionCase{"Text", "[String(u) === u.href, JSON.stringify({u: new URL('a:b')})]",
                       "true,{\"u\":\"a:b\"}"},
        ExpressionCase{
            "FunctionsNeedAUrl",
            "['href', 'host', 'protocol'].every((name) => {"
            "  const {get, set} = Object.getOwnPropertyDescriptor(URL.prototype, name);"
            "  return [{}, URL.prototype, document.documentElement].every((e) =>"
            "      nameOfError(() => get.call(e)) + nameOfError(() => set.call(e, 'a:b'))"
            "          === 'TypeErrorTypeError');"
            "})",
            "true"}),
    CaseName);

/// The engine's memory holds the texts, so its limit also ends a script that keeps many.
TEST_F(DomBindingsTest, UrlsReachTheMemoryLimit) {
  ScriptOptions options = TestOptions();
  options.limits.memoryBytes = 4 * 1024 * 1024;
  load("", std::move(options));
  EXPECT_THAT(run("const text = 'http://h/' + 'x'.repeat(100000);"
                  "for (let i = 0; i < 200; ++i) new URL(text).hash = i;"),
              Eq(std::nullopt));
  EXPECT_THAT(run("const kept = []; for (let i = 0; i < 200; ++i) kept.push(new URL(text));"),
              IsError(ScriptErrorType::MemoryLimit));
}

}  // namespace
}  // namespace donner::script
