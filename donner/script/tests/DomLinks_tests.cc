#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "donner/script/DomBindings.h"
#include "donner/script/tests/DomBindingsTestUtils.h"

using testing::Eq;

namespace donner::script {
namespace {

constexpr std::string_view kFunctions =
    "const byId = (id) => document.getElementById(id);"
    "const newLink = (href) => { const e = document.createElementNS('http://www.w3.org/2000/svg', "
    "'a');"
    "    if (href !== undefined) e.setAttribute('href', href); return e; };"
    "const nameOfError = (f) => { try { f(); return 'none'; } catch (e) { return e.name; } };";

/// Expressions with this document. The variables a and g are the elements with these ids.
class LinkExpressionTest : public DomBindingsTest,
                           public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    load(R"(<a id="a" rel="noopener x" type="text/html" hreflang="en" class="y"/><g id="g"/>)");
    ASSERT_THAT(run(std::string(kFunctions) + "const [a, g] = ['a', 'g'].map(byId);"),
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
        ExpressionCase{
            "IndexesAreReadOnly",
            "(a.relList[0] = 'p', a.relList[2] = 'q', a.relList.add('r'),"
            " [delete a.relList[1], Object.keys(a.relList), a.relList[0], a.relList[2]])",
            "false,0,1,2,noopener,r"},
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

/// Expressions with a document from `http://example.com/dir/doc.svg?q#f`. The variable a is an
/// absolute link, b a relative one, x one with an attribute in the namespace of XLink.
class LinkUrlExpressionTest : public DomBindingsTest,
                              public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    svg::SVGDocument::Settings settings;
    settings.documentUrl = "http://example.com/dir/doc.svg?q#f";
    load(
        R"(<a id="a" href="https://user:pass@Example.org:8080/p/./a b?q#f"/><a id="b" href="../c"/>)"
        R"(<a id="x" xmlns:l="http://www.w3.org/1999/xlink" l:href="d"/>)",
        TestOptions(), std::move(settings));
    ASSERT_THAT(run(std::string(kFunctions) +
                    "const parts = ['protocol', 'username', 'password', 'host', 'hostname', 'port',"
                    "    'pathname', 'search', 'hash'];"
                    "const all = (e) => [e.origin, ...parts.map((name) => e[name])].join('|');"
                    "const [a, b, x] = ['a', 'b', 'x'].map(byId);"),
                Eq(std::nullopt));
  }
};

TEST_P(LinkUrlExpressionTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Get, LinkUrlExpressionTest,
    testing::Values(
        ExpressionCase{"Absolute", "all(a)",
                       "https://example.org:8080|https:|user|pass|example.org:8080|example.org|"
                       "8080|/p/a%20b|?q|#f"},
        ExpressionCase{"Relative", "all(b)",
                       "http://example.com|http:|||example.com|example.com||/c||"},
        ExpressionCase{"OnlyFragment", "all(newLink('#z'))",
                       "http://example.com|http:|||example.com|example.com||/dir/doc.svg|?q|#z"},
        ExpressionCase{"XLink", "x.pathname", "/dir/d"},
        ExpressionCase{"HrefHidesXLink", "(x.setAttribute('href', 'e'), x.pathname)", "/dir/e"},
        ExpressionCase{"NoHref", "all(newLink())", "|:||||||||"},
        ExpressionCase{"NotValid", "all(newLink('http://a b/'))", "|:||||||||"},
        ExpressionCase{
            "HrefIsNoString",
            "[a.href instanceof SVGAnimatedString, a.href.baseVal === a.getAttribute('href'),"
            "    a.toString === Object.prototype.toString]",
            "true,true,true"},
        ExpressionCase{"NeedsALink",
                       "['origin', ...parts].every((name) => {"
                       "  const {get, set} ="
                       "      Object.getOwnPropertyDescriptor(SVGAElement.prototype, name);"
                       "  return nameOfError(() => get.call(document.documentElement))"
                       "      + nameOfError(() => set.call({}, '')) === 'TypeErrorTypeError';"
                       "})",
                       "true"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Set, LinkUrlExpressionTest,
    testing::Values(
        ExpressionCase{"All",
                       "(a.protocol = 'http', a.username = 'u', a.password = 'p', a.host = 'h:1',"
                       " a.hostname = 'i', a.port = 2, a.pathname = 'x', a.search = 'y',"
                       " a.hash = 'z', a.getAttribute('href'))",
                       "http://u:p@i:2/x?y#z"},
        ExpressionCase{"OriginCannotBeWritten", "(a.origin = 'http://h', a.origin)",
                       "https://example.org:8080"},
        ExpressionCase{"MakesARelativeUrlAbsolute", "(b.hash = 'z', b.getAttribute('href'))",
                       "http://example.com/c#z"},
        ExpressionCase{"XLink", "(x.port = 1, [x.getAttribute('l:href'), x.hasAttribute('href')])",
                       "http://example.com:1/dir/d,false"},
        ExpressionCase{"OnlyHrefIfThereAreBoth",
                       "(x.setAttribute('href', 'e'), x.port = 1,"
                       " [x.getAttribute('l:href'), x.getAttribute('href')])",
                       "d,http://example.com:1/dir/e"},
        ExpressionCase{"NoHref",
                       "(e => (parts.forEach((name) => { e[name] = 'http'; }),"
                       "    e.hasAttribute('href')))(newLink())",
                       "false"},
        ExpressionCase{"NotValid",
                       "(e => (e.protocol = 'http', e.host = 'h', e.getAttribute('href')))"
                       "    (newLink('http://a b/'))",
                       "http://a b/"},
        ExpressionCase{"PartThatTheUrlCannotHave",
                       "(e => (['username', 'password', 'host', 'hostname', 'port', 'pathname']"
                       "    .forEach((name) => { e[name] = '1'; }), e.getAttribute('href')))"
                       "    (newLink('MAILTO:a'))",
                       "MAILTO:a"},
        ExpressionCase{
            "ArgumentThatChangesTheLink",
            "(a.hash = { toString() { a.setAttribute('href', 'http://h/'); return 'z' } },"
            " a.getAttribute('href'))",
            "http://h/#z"}),
    CaseName);

/// Without an absolute URL of the document, there is nothing to resolve a relative link against.
TEST_F(DomBindingsTest, LinksInADocumentWithoutUrl) {
  for (const char* const documentUrl : {"", "drawing.svg"}) {
    SCOPED_TRACE(documentUrl);
    svg::SVGDocument::Settings settings;
    settings.documentUrl = documentUrl;
    load("", TestOptions(), std::move(settings));
    ASSERT_THAT(run(kFunctions), Eq(std::nullopt));
    EXPECT_THAT(evaluate("((e) => { e.port = 1; return e.getAttribute('href'); })"
                         "(newLink('http://h/a'))"),
                Eq("http://h:1/a"));
    EXPECT_THAT(evaluate("['a', '#a', ''].map(newLink).map((e) =>"
                         "    ['origin', 'protocol', 'host', 'pathname', 'search', 'hash'].map("
                         "        (name) => e[name]).join('|')).join()"),
                Eq("|:||||,|:||||,|:||||"));
    EXPECT_THAT(evaluate("['a', '#x'].map(newLink).map((e) => {"
                         "    for (const name of ['protocol', 'username', 'password', 'host',"
                         "        'hostname', 'port', 'pathname', 'search', 'hash']) e[name] = '1';"
                         "    return e.getAttribute('href'); })"),
                Eq("a,#x"));
  }
}

/// Each change writes the whole URL.
TEST_F(DomBindingsTest, ChangesOfALinkReachTheWriteLimit) {
  ScriptOptions options = TestOptions();
  options.limits.writtenBytes = 10'000;
  load(R"(<a id="a"/>)", std::move(options));
  EXPECT_THAT(run("const a = document.getElementById('a');"
                  "a.setAttribute('href', 'http://h/' + 'x'.repeat(1000));"
                  "for (let i = 0; i < 20; ++i) a.port = i;"),
              IsError(ScriptErrorType::WriteLimit));
}

TEST_F(DomBindingsTest, LongUrlsAreRefused) {
  load(R"(<a id="a"/>)");
  EXPECT_THAT(run("const a = document.getElementById('a');"
                  "a.setAttribute('href', 'http://h/');"
                  "a.pathname = 'x'.repeat(2 * 1024 * 1024);"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("a.getAttribute('href')"), Eq("http://h/"));
}

}  // namespace
}  // namespace donner::script
