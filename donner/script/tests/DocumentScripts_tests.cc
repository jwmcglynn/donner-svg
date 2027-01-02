#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/SVGAnimationElement.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RendererImage.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"
#include "donner/svg/source/SourceView.h"

namespace donner::script {
namespace {

using svg::DomEvent;
using svg::SVGDocument;
using svg::SVGElement;
using svg::parser::SVGParser;
using testing::ElementsAre;
using testing::Eq;
using testing::Field;
using testing::Gt;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;
using testing::SizeIs;

/// Get the text of each diagnostic.
std::vector<std::string> Reasons(const std::vector<ParseDiagnostic>& diagnostics) {
  std::vector<std::string> result;
  for (const ParseDiagnostic& diagnostic : diagnostics) {
    result.emplace_back(diagnostic.reason);
  }
  return result;
}

/// Parser options with limits that end a script at the same place on every computer.
SVGParser::Options TestOptions() {
  SVGParser::Options options;
  options.scriptLimits.runTime = std::chrono::hours(1);
  options.scriptLimits.loadTime = std::chrono::hours(1);
  options.scriptLimits.timeChecks = 10'000;
  return options;
}

std::string Source(std::string_view contents, std::string_view attributes = "") {
  return R"(<svg xmlns="http://www.w3.org/2000/svg" id="root" )" + std::string(attributes) + ">" +
         std::string(contents) + "</svg>";
}

class DocumentScriptsTest : public testing::Test {
protected:
  SVGDocument parse(std::string_view source, const SVGParser::Options& options = TestOptions(),
                    SVGDocument::Settings settings = {}) {
    ParseWarningSink sink;
    ParseResult<SVGDocument> result =
        SVGParser::ParseSVG(source, sink, options, std::move(settings));
    EXPECT_THAT(result, NoParseError());
    warnings = Reasons(sink.warnings());
    return std::move(result).result();
  }

  std::vector<std::string> warnings;  ///< Warnings of the last call of \ref parse.
};

/// Get an attribute of the root element.
std::optional<std::string> RootAttribute(const SVGDocument& document, std::string_view name) {
  const std::optional<RcString> value = document.svgElement().getAttribute(name);
  return value ? std::make_optional(std::string(*value)) : std::nullopt;
}

/// Send an event to the element with an id. Returns whether the default action was not prevented.
bool Send(SVGDocument& document, std::string_view id, std::string_view type) {
  DomEvent event(type, {.bubbles = true, .cancelable = true});
  const auto result = document.getElementById(id)->dispatchEvent(event);
  EXPECT_TRUE(result.has_value());
  return result.has_value() && result.value();
}

constexpr std::string_view kSetsAttribute =
    "<script>document.documentElement.setAttribute('ran', 'yes')</script>";

TEST_F(DocumentScriptsTest, ScriptsRunOnlyWithTheSetting) {
  SVGDocument document = parse(Source(kSetsAttribute, "onclick=\"this.setAttribute('b', 'c')\""));
  Send(document, "root", "click");
  document.setTime(1.0);
  EXPECT_THAT(document.takeScriptDiagnostics(), IsEmpty());
  EXPECT_THAT(warnings, IsEmpty());
#ifdef DONNER_SCRIPTING_ENABLED
  EXPECT_THAT(RootAttribute(document, "ran"), Optional(std::string("yes")));
  EXPECT_THAT(RootAttribute(document, "b"), Optional(std::string("c")));
#else
  EXPECT_THAT(RootAttribute(document, "ran"), testing::Eq(std::nullopt));
  EXPECT_THAT(RootAttribute(document, "b"), testing::Eq(std::nullopt));
#endif
}

#ifdef DONNER_SCRIPTING_ENABLED

/// Gets the attribute `log` of the root element, which the scripts of these tests add to.
std::string Log(const SVGDocument& document) {
  return RootAttribute(document, "log").value_or("");
}

/// Defines `log(text)`, which adds to the attribute `log` of the root element.
constexpr std::string_view kDefineLog = R"(<script>
  const root = document.documentElement;
  function log(text) { root.setAttribute('log', (root.getAttribute('log') || '') + text + ';'); }
</script>)";

std::string WithLog(std::string_view contents, std::string_view attributes = "") {
  return Source(std::string(kDefineLog) + std::string(contents), attributes);
}

TEST_F(DocumentScriptsTest, ElementsRunInOrderAndSeeTheEntireDocument) {
  const SVGDocument document =
      parse(WithLog(R"(
    <script>log(document.getElementById('later') !== null)</script>
    <g><script type="text/ecmascript"><![CDATA[ if (1 < 2) log('nested'); ]]></script></g>
    <rect id="later"/>
    <script type="Application/JavaScript">log('last')</script>)",
                    R"svg(onload="log('load ' + (evt.target === this))")svg"));
  EXPECT_THAT(warnings, IsEmpty());
  EXPECT_EQ(Log(document), "true;nested;last;load true;");
}

TEST_F(DocumentScriptsTest, ParseXmlDocumentRunsScripts) {
  ParseResult<xml::XMLDocument> xml = xml::XMLParser::Parse(Source(kSetsAttribute));
  ASSERT_THAT(xml, NoParseError());
  ParseWarningSink sink;
  ParseResult<SVGDocument> result =
      SVGParser::ParseXMLDocument(std::move(xml).result(), sink, TestOptions());
  ASSERT_THAT(result, NoParseError());
  EXPECT_THAT(RootAttribute(result.result(), "ran"), Optional(std::string("yes")));
}

/// The parser does not have the text here, so the lines count from the start of the code.
TEST_F(DocumentScriptsTest, ErrorsOfAnXmlDocumentCountTheLinesOfTheScript) {
  ParseResult<xml::XMLDocument> xml =
      xml::XMLParser::Parse(Source("\n\n<script>\nmissing()</script>"));
  ASSERT_THAT(xml, NoParseError());
  ParseWarningSink sink;
  ASSERT_THAT(SVGParser::ParseXMLDocument(std::move(xml).result(), sink, TestOptions()),
              NoParseError());
  EXPECT_THAT(Reasons(sink.warnings()), ElementsAre(HasSubstr("in line 2")));
}

TEST_F(DocumentScriptsTest, DocumentsWithoutScriptsHaveNoEngine) {
  EXPECT_EQ(parse(Source("<rect/>")).handle()->scriptHost(), nullptr);
  EXPECT_NE(parse(Source("<rect onclick=''/>")).handle()->scriptHost(), nullptr);
  EXPECT_NE(parse(Source("<script/>")).handle()->scriptHost(), nullptr);
}

TEST_F(DocumentScriptsTest, OptionsAndModesTurnScriptsOff) {
  const std::string source = Source(kSetsAttribute);
  SVGParser::Options options = TestOptions();
  options.runScripts = false;
  const SVGDocument withoutScripts = parse(source, options);
  EXPECT_EQ(withoutScripts.handle()->scriptHost(), nullptr);
  EXPECT_EQ(RootAttribute(withoutScripts, "ran"), std::nullopt);

  ParseWarningSink sink;
  xml::XMLDocument xmlDocument = xml::XMLParser::Parse(source).result();
  const SVGDocument fromXml =
      SVGParser::ParseXMLDocument(std::move(xmlDocument), sink, options).result();
  EXPECT_EQ(fromXml.handle()->scriptHost(), nullptr);

  for (const auto mode : {svg::ProcessingMode::SecureStatic, svg::ProcessingMode::SecureAnimated}) {
    SVGDocument::Settings settings;
    settings.processingMode = mode;
    EXPECT_EQ(parse(source, TestOptions(), std::move(settings)).handle()->scriptHost(), nullptr);
  }
}

/// A view shows the text of the file, so nothing can change the document before the view exists.
TEST_F(DocumentScriptsTest, OpeningASourceViewDoesNotRunScripts) {
  const std::string source = Source(kSetsAttribute);
  svg::source::SourceView::Options options;
  options.parseOptions = TestOptions();
  ParseWarningSink sink;
  ParseResult<svg::source::SourceView> view = svg::source::SourceView::Open(source, sink, options);
  ASSERT_THAT(view, NoParseError());
  EXPECT_EQ(view.result().document().handle()->scriptHost(), nullptr);
  EXPECT_EQ(RootAttribute(view.result().document(), "ran"), std::nullopt);
}

/// A script would change the document while the view applies the edit.
TEST_F(DocumentScriptsTest, ScriptsTypedIntoASourceViewDoNotRun) {
  const std::string source = Source("<g/>");
  svg::source::SourceView::Options options;
  options.parseOptions = TestOptions();
  ParseWarningSink sink;
  ParseResult<svg::source::SourceView> parsed =
      svg::source::SourceView::Open(source, sink, options);
  ASSERT_THAT(parsed, NoParseError());
  svg::source::SourceView& view = parsed.result();
  const svg::source::SourceEditResult edit =
      view.applyEdit({.start = source.find("<g/>"),
                      .end = source.find("<g/>"),
                      .replacement = std::string(kSetsAttribute),
                      .expectedVersion = std::nullopt});
  EXPECT_TRUE(edit.accepted) << edit.failureReason;
  EXPECT_THAT(view.sourceText(), testing::HasSubstr(kSetsAttribute));
  EXPECT_NE(view.document().querySelector("script"), std::nullopt);
  EXPECT_EQ(RootAttribute(view.document(), "ran"), std::nullopt);
}

TEST_F(DocumentScriptsTest, ScriptsThatAreNotSupportedAreReported) {
  const SVGDocument document = parse(WithLog(R"svg(
    <script href="other.js">log('href')</script>
    <script type="module">log('module')</script>
    <script type="application/json">{"data": 1}</script>
    <script type=" Text/JavaScript ">log('spaces')</script>
    <script type=" ">log('only a space')</script>
    <script>
      const added = document.createElementNS(root.namespaceURI, 'script');
      added.textContent = "log('added')";
      root.appendChild(added);
      log('end');
    </script>)svg"));
  EXPECT_EQ(Log(document), "spaces;end;");
  EXPECT_THAT(warnings, ElementsAre("Scripts from other files are not supported",
                                    "Modules are not supported"));
}

TEST_F(DocumentScriptsTest, NestedScriptsRunOnlyTheirOwnText) {
  const SVGDocument document = parse(WithLog(R"svg(
    <script>log('a');<script>log('b');<script>log('c')</script></script>log('d')</script>)svg"));
  EXPECT_THAT(warnings, IsEmpty());
  EXPECT_EQ(Log(document), "a;d;b;c;");
}

TEST_F(DocumentScriptsTest, ScriptsThatAreTooLongDoNotRun) {
  SVGParser::Options options = TestOptions();
  options.scriptLimits.sourceBytes = 1000;
  const std::string padding(1000, ' ');
  const SVGDocument document =
      parse(WithLog("<script>log('long')" + padding + "</script>" +
                    "<script>log('nested')<script>" + padding + "/**/</script></script>"),
            options);
  EXPECT_THAT(warnings, ElementsAre(HasSubstr("too long"), HasSubstr("too long")));
  EXPECT_EQ(Log(document), "nested;");
}

// Counting the lines from the start of the file for each script would read 100 GB here.
TEST_F(DocumentScriptsTest, ManyScriptsAfterALongText) {
  std::string scripts;
  for (int i = 0; i < 20'000; ++i) {
    scripts += "<script/>";
  }
  parse(Source("<!--" + std::string(5'000'000, ' ') + "-->" + scripts +
               "\n<script>\n\nmissing()</script>"));
  EXPECT_THAT(warnings, ElementsAre(HasSubstr("in line 4")));
}

/// The position of the warning, which a program prints before the message.
TEST_F(DocumentScriptsTest, WarningsHaveTheLineOfTheElement) {
  ParseWarningSink sink;
  ASSERT_THAT(SVGParser::ParseSVG(Source("\n\n<script>\nmissing()</script>"), sink, TestOptions()),
              NoParseError());
  ASSERT_THAT(sink.warnings(), testing::SizeIs(1));
  const auto line = sink.warnings()[0].range.start.lineInfo;
  ASSERT_TRUE(line.has_value());
  EXPECT_EQ(line->line, 3u);
}

TEST_F(DocumentScriptsTest, AnErrorEndsOnlyOneScript) {
  SVGDocument document =
      parse(WithLog("<script>\n\nthrow new Error('first')</script>"
                    "<script>this is not JavaScript</script>"
                    "<script>log('next')</script>",
                    "onclick=\"throw new Error('click')\" onload='('"));
  EXPECT_EQ(Log(document), "next;");
  // The two scripts are in lines 6 and later, because kDefineLog has four lines.
  EXPECT_THAT(warnings, ElementsAre(HasSubstr("in line 6: Error: first"), HasSubstr("SyntaxError"),
                                    HasSubstr("SyntaxError")));

  EXPECT_THAT(document.takeScriptDiagnostics(), IsEmpty());
  Send(document, "root", "click");
  EXPECT_THAT(Reasons(document.takeScriptDiagnostics()), ElementsAre(HasSubstr("Error: click")));
  EXPECT_THAT(document.takeScriptDiagnostics(), IsEmpty());
}

TEST_F(DocumentScriptsTest, KindOfAnErrorSaysIfAllScriptsEnded) {
  const auto kind = [](DiagnosticKind value) { return Field(&ParseDiagnostic::kind, value); };
  SVGDocument document = parse(Source("", "onclick='throw 1' onfocus='for (;;) {}'"));
  Send(document, "root", "click");
  Send(document, "root", "focus");
  EXPECT_THAT(document.takeScriptDiagnostics(),
              ElementsAre(kind(DiagnosticKind::ScriptError), kind(DiagnosticKind::ScriptsStopped)));
}

TEST_F(DocumentScriptsTest, KeepsAtMostOneHundredErrors) {
  SVGDocument document = parse(Source("", "onclick='throw 1'"));
  for (int i = 0; i < 103; ++i) {
    Send(document, "root", "click");
  }
  const std::vector<std::string> reasons = Reasons(document.takeScriptDiagnostics());
  ASSERT_THAT(reasons, SizeIs(101));
  EXPECT_EQ(reasons.back(), "3 more script errors were dropped");
}

TEST_F(DocumentScriptsTest, KeepsTheErrorThatStoppedAllScriptsAfterOneHundredOthers) {
  SVGDocument document = parse(Source(R"(<script>
    for (let i = 100; i > 0; --i) {
      setTimeout(() => { throw i; });
    }
    setTimeout(() => { for (;;) {} });
  </script>)"));
  EXPECT_THAT(warnings, IsEmpty());

  document.setTime(1.0);
  const std::vector<ParseDiagnostic> diagnostics = document.takeScriptDiagnostics();
  ASSERT_THAT(diagnostics, SizeIs(101));
  EXPECT_EQ(diagnostics.back().kind, DiagnosticKind::ScriptsStopped);
  EXPECT_THAT(std::string(diagnostics.back().reason), HasSubstr("takes too long"));
}

TEST_F(DocumentScriptsTest, ErrorThatStoppedAllScriptsNeedsNoPlaceAmongTheWarnings) {
  SVGParser::Options tooLittleMemory = TestOptions();
  tooLittleMemory.scriptLimits.memoryBytes = 1024;
  const std::string source = Source("<script>throw 1</script><script>for (;;) {}</script>");
  for (const auto& [options, reason] :
       {std::pair(TestOptions(), "takes too long"), std::pair(tooLittleMemory, "to start")}) {
    SCOPED_TRACE(reason);
    ParseWarningSink full = ParseWarningSink::Bounded(0, 0);
    EXPECT_THAT(SVGParser::ParseSVG(source, full, options), NoParseError());
    ASSERT_THAT(Reasons(full.warnings()), ElementsAre(HasSubstr(reason)));
    EXPECT_EQ(full.warnings().front().kind, DiagnosticKind::ScriptsStopped);
  }
}

TEST_F(DocumentScriptsTest, LoadTimeCoversAllElements) {
  SVGParser::Options options = TestOptions();
  options.scriptLimits.loadTime = std::chrono::milliseconds(0);
  const SVGDocument document = parse(Source(kSetsAttribute), options);
  EXPECT_THAT(RootAttribute(document, "ran"), testing::Eq(std::nullopt));
  EXPECT_THAT(warnings, ElementsAre("The scripts together reached the time limit"));
}

TEST_F(DocumentScriptsTest, LimitsThatAreTooLowAreReported) {
  SVGParser::Options options = TestOptions();
  options.scriptLimits.memoryBytes = 1024;
  const SVGDocument document = parse(Source(kSetsAttribute), options);
  EXPECT_EQ(document.handle()->scriptHost(), nullptr);
  EXPECT_THAT(warnings, ElementsAre(HasSubstr("higher memory or time limit")));
}

TEST_F(DocumentScriptsTest, EventAttributesRunBeforeOtherListeners) {
  SVGDocument document = parse(WithLog(R"svg(
    <g id="g" onclick="log('g ' + evt.target.id + ' ' + event.currentTarget.id)">
      <rect id="a" onclick="log('attribute ' + (evt === event) + ' ' + (this.id))"/>
    </g>
    <script>
      const a = document.getElementById('a');
      a.addEventListener('click', () => log('listener'));
      a.addEventListener('click', () => log('capture'), true);
    </script>)svg"));
  Send(document, "a", "click");
  EXPECT_EQ(Log(document), "capture;attribute true a;listener;g a g;");
  EXPECT_THAT(document.takeScriptDiagnostics(), IsEmpty());
}

TEST_F(DocumentScriptsTest, ScriptOfTheDocumentMovesTheFocusToElementsWithEventAttributes) {
  SVGDocument document = parse(WithLog(R"svg(
    <rect id="a" tabindex="0" onfocus="log('focus a')" onblur="log('blur a')"/>
    <a id="b" href="#a" onfocus="log('focus ' + document.activeElement.id)"/>
    <script>document.getElementById('a').focus(); document.getElementById('b').focus();</script>)svg"));
  EXPECT_THAT(warnings, IsEmpty());
  EXPECT_THAT(Log(document), testing::Eq("focus a;blur a;focus b;"));
  EXPECT_THAT(document.getElementById("b"), Optional(document.activeElement()));
}

TEST_F(DocumentScriptsTest, EventAttributesFollowChangesAndCopies) {
  SVGDocument document = parse(WithLog(R"svg(
    <rect id="a" onclick="log('old')"/>
    <script>
      const copy = document.getElementById('a').cloneNode(true);
      copy.id = 'b';
      root.appendChild(copy);
    </script>)svg"));
  SVGElement a = *document.getElementById("a");
  std::ignore = a.setAttribute("onclick", "log('new')");
  Send(document, "a", "click");
  Send(document, "b", "click");
  a.removeAttribute("onclick");
  Send(document, "a", "click");
  EXPECT_EQ(Log(document), "new;old;");
}

TEST_F(DocumentScriptsTest, EventAttributesCanStopAndPreventEvents) {
  SVGDocument document = parse(WithLog(R"svg(
    <rect id="returns" onclick="return false"/>
    <rect id="prevents" onclick="evt.preventDefault()"/>
    <rect id="nothing" onclick="return 0"/>
    <g onclick="log('g')"><rect id="stops" onclick="evt.stopImmediatePropagation()"/></g>
    <script>
      document.getElementById('stops').addEventListener('click', () => log('listener'));
    </script>)svg"));
  EXPECT_FALSE(Send(document, "returns", "click"));
  EXPECT_FALSE(Send(document, "prevents", "click"));
  EXPECT_TRUE(Send(document, "nothing", "click"));
  EXPECT_TRUE(Send(document, "stops", "click"));
  EXPECT_EQ(Log(document), "");
}

TEST_F(DocumentScriptsTest, EventAttributeKeepsItsEventFromAnAnimation) {
  SVGDocument document = parse(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg">
      <rect id="a" onclick="return false">
        <set id="prevented" attributeName="x" to="5" begin="click"/>
      </rect>
      <rect id="b" onclick="return true">
        <set id="started" attributeName="x" to="5" begin="click"/>
      </rect>
    </svg>)svg");
  const auto hasStart = [&](std::string_view id) {
    return document.getElementById(id)->cast<svg::SVGAnimationElement>().getStartTime().has_value();
  };
  EXPECT_FALSE(Send(document, "a", "click"));
  EXPECT_TRUE(Send(document, "b", "click"));
  EXPECT_THAT(document.takeScriptDiagnostics(), IsEmpty());
  EXPECT_FALSE(hasStart("prevented"));
  EXPECT_TRUE(hasStart("started"));
}

TEST_F(DocumentScriptsTest, EventAttributesExistOnlyForKnownEvents) {
  SVGDocument document = parse(WithLog("", "onsave=\"log('save')\" onClick=\"log('case')\""));
  Send(document, "root", "save");
  Send(document, "root", "click");
  EXPECT_EQ(Log(document), "");
}

TEST_F(DocumentScriptsTest, EventAttributeThatEndsItsFunctionIsAnError) {
  SVGDocument document =
      parse(WithLog("", "onclick=\"} log('outside'); function f() {\" onfocus=\"log(1) // x\""));
  Send(document, "root", "click");
  EXPECT_EQ(Log(document), "");
  EXPECT_THAT(Reasons(document.takeScriptDiagnostics()), ElementsAre(HasSubstr("SyntaxError")));
  Send(document, "root", "focus");
  EXPECT_EQ(Log(document), "1;");
}

TEST_F(DocumentScriptsTest, EventAttributesUseNamesOfTheElementAndTheDocument) {
  SVGDocument document = parse(WithLog(R"svg(
    <rect id="a" onclick="setAttribute('fill', 'lime'); log(id + ' ' + documentElement.id)"/>
    <rect id="b" onclick="'use strict'; const id = 'own'; log(id + ' ' + typeof missing)"/>)svg"));
  Send(document, "a", "click");
  Send(document, "b", "click");
  EXPECT_THAT(document.takeScriptDiagnostics(), IsEmpty());
  EXPECT_EQ(Log(document), "a root;own undefined;");
  EXPECT_THAT(document.getElementById("a")->getAttribute("fill"), Optional(RcString("lime")));
}

TEST_F(DocumentScriptsTest, EventAttributesDoNotUseAReplacedFunctionConstructor) {
  SVGDocument document = parse(WithLog("<script>Function = () => () => log('replaced')</script>",
                                       "onclick=\"log('original')\""));
  Send(document, "root", "click");
  EXPECT_EQ(Log(document), "original;");
}

TEST_F(DocumentScriptsTest, LongEventAttributesDoNotRun) {
  SVGParser::Options options = TestOptions();
  options.scriptLimits.sourceBytes = 100;
  SVGDocument document =
      parse(Source("", "onclick=\"" + std::string(101, ' ') + "\" onfocus=\"\""), options);
  Send(document, "root", "click");
  EXPECT_THAT(Reasons(document.takeScriptDiagnostics()), ElementsAre(HasSubstr("too long")));
  Send(document, "root", "focus");
  EXPECT_THAT(document.takeScriptDiagnostics(), IsEmpty());
}

TEST_F(DocumentScriptsTest, SetTimeRunsTimers) {
  SVGDocument document = parse(WithLog(R"(<script>
    setTimeout(() => log('timer'), 500);
    requestAnimationFrame(time => log('frame ' + time));
    setTimeout(() => { throw new Error('late') }, 2000);
  </script>)"));
  EXPECT_THAT(document.nextScriptTime(), Optional(0.0));
  document.setTime(0.0);
  EXPECT_EQ(Log(document), "frame 0;");
  EXPECT_THAT(document.nextScriptTime(), Optional(0.5));
  document.setTime(1.0);
  EXPECT_EQ(Log(document), "frame 0;timer;");
  EXPECT_THAT(document.nextScriptTime(), Optional(2.0));
  document.setTime(2.0);
  EXPECT_THAT(document.nextScriptTime(), Eq(std::nullopt));
  EXPECT_THAT(Reasons(document.takeScriptDiagnostics()), ElementsAre(HasSubstr("Error: late")));
}

TEST_F(DocumentScriptsTest, SetTimeWithAccessRunsNoScripts) {
  SVGDocument document = parse(WithLog("<script>setTimeout(() => log('timer'))</script>"));
  document.setThreadingMode(svg::ThreadingMode::ConcurrentDom);
  {
    const svg::DocumentWriteAccess access = document.writeAccess();
    document.setTime(1.0);
    EXPECT_THAT(document.nextScriptTime(), Eq(std::nullopt));
  }
  EXPECT_EQ(Log(document), "");
  EXPECT_THAT(Reasons(document.takeScriptDiagnostics()),
              ElementsAre(HasSubstr("holds access"), HasSubstr("holds access")));
  document.setTime(1.0);
  EXPECT_EQ(Log(document), "timer;");
}

TEST_F(DocumentScriptsTest, TheSameScriptGivesTheSameDocument) {
  const std::string source = WithLog(R"(<script>
    log(Math.random()); log(Date.now()); log(new Date().toString());
  </script>)");
  const SVGDocument first = parse(source);
  EXPECT_THAT(Log(first), Not(IsEmpty()));
  EXPECT_EQ(Log(first), Log(parse(source)));
}

TEST_F(DocumentScriptsTest, AnimationEventsFireListenersAndAttributes) {
  SVGDocument document = parse(WithLog(R"svg(
    <rect id="box" x="0" width="10" height="10" onbegin="log('rect-onbegin')">
      <animate id="anim" attributeName="x" from="0" to="10" begin="0s" dur="1s" repeatCount="3"
        onbegin="log('attr-begin ' + (evt instanceof TimeEvent) + ' ' + evt.detail + ' ' + (evt.view === null) + ' ' + evt.bubbles + ' ' + evt.cancelable + ' ' + evt.isTrusted)"
        onrepeat="log('attr-repeat ' + evt.detail)"
        onend="log('attr-end ' + evt.detail)"/>
    </rect>
    <script>
      const anim = document.getElementById('anim');
      for (const name of ['beginEvent', 'repeatEvent', 'endEvent']) {
        anim.addEventListener(name, e => log(name + ' ' + e.detail));
      }
      document.getElementById('box').addEventListener('beginEvent', e => log('box ' + e.type));
    </script>)svg"));
  document.setTime(0.0);
  document.setTime(0.0);
  document.setTime(1.5);
  document.setTime(3.0);
  document.setTime(0.5);
  document.setTime(2.5);
  Send(document, "box", "beginEvent");
  EXPECT_THAT(document.takeScriptDiagnostics(), IsEmpty());
  EXPECT_EQ(Log(document),
            "attr-begin true 0 true false false true;beginEvent 0;"
            "attr-repeat 1;repeatEvent 1;"
            "attr-repeat 2;repeatEvent 2;"
            "attr-end 0;endEvent 0;"
            "box beginEvent;");
}

TEST_F(DocumentScriptsTest, AnimationEventsSkipWhenThreadHoldsAccess) {
  SVGDocument document = parse(WithLog(R"svg(
    <rect width="10" height="10">
      <animate attributeName="x" from="0" to="10" begin="0s" dur="1s" onbegin="log('begin')"/>
    </rect>)svg"));
  document.setThreadingMode(svg::ThreadingMode::ConcurrentDom);
  {
    const svg::DocumentWriteAccess access = document.writeAccess();
    document.setTime(0.0);
  }
  EXPECT_EQ(Log(document), "");
  EXPECT_THAT(Reasons(document.takeScriptDiagnostics()), ElementsAre(HasSubstr("holds access")));
  document.setTime(0.0);
  EXPECT_EQ(Log(document), "begin;");
}

TEST_F(DocumentScriptsTest, ReleasingTheLastHandleInACallbackIsSafe) {
  std::optional<SVGDocument> document =
      parse(WithLog("<script>setTimeout(() => root.dispatchEvent(new Event('release')))</script>"));
  std::ignore = document->svgElement().addEventListener(
      "release", [&document](DomEvent&) { document.reset(); });
  SVGDocument& reference = *document;
  reference.setTime(1.0);
  EXPECT_THAT(document, testing::Eq(std::nullopt));
}

TEST_F(DocumentScriptsTest, ImagesFromTheCallbackOfAnApplicationRunNoScripts) {
  const std::string image = Source(kSetsAttribute);
  std::vector<bool> hasHost;
  SVGDocument::Settings settings;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& data,
                                  ParseWarningSink& sink) -> std::optional<svg::SVGDocumentHandle> {
    const std::string source(data.begin(), data.end());
    ParseResult<SVGDocument> svg = SVGParser::ParseSVG(source, sink, TestOptions());
    ParseResult<xml::XMLDocument> xml = xml::XMLParser::Parse(source);
    ParseResult<SVGDocument> fromXml =
        SVGParser::ParseXMLDocument(std::move(xml).result(), sink, TestOptions());
    hasHost.push_back(svg.result().handle()->scriptHost() != nullptr);
    hasHost.push_back(fromXml.result().handle()->scriptHost() != nullptr);
    return svg.result().handle();
  };
  std::string encoded;
  for (const char c : image) {
    constexpr std::string_view kDigits = "0123456789ABCDEF";
    encoded += {'%', kDigits[static_cast<unsigned char>(c) >> 4u],
                kDigits[static_cast<unsigned char>(c) & 15u]};
  }
  SVGDocument document =
      parse(Source(R"(<image width="1" height="1" href="data:image/svg+xml,)" + encoded + R"("/>)"),
            TestOptions(), std::move(settings));
  svg::Renderer().draw(document);
  EXPECT_THAT(hasHost, ElementsAre(false, false));
}

/// Has no files, and writes down which ones it was asked for.
class EmptyLoader final : public svg::ResourceLoaderInterface {
public:
  explicit EmptyLoader(std::vector<std::string>& urls) : urls_(urls) {}

  std::variant<std::vector<uint8_t>, svg::ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    urls_.emplace_back(url);
    return svg::ResourceLoaderError::NotFound;
  }

private:
  std::vector<std::string>& urls_;
};

/// What the application sees of a document with missing files and other errors.
struct LoadedAndDrawn {
  std::vector<std::string> urlsOfLoad;  ///< Files that were requested before the first draw.
  std::vector<std::string> urls;        ///< Files that were requested until after the first draw.
  std::vector<std::string> warnings;    ///< Warnings of the parser and of the first draw.
};

constexpr std::string_view kWithErrors = R"(
  <style>
    @font-face { font-family: Missing; src: url(missing.woff); }
    g { stroke-width: wide; }
    #target { fill: 1 2 3; }
  </style>
  <image width="10" height="10" href="missing.png"/>
  <use id="loop" href="#loop"/>
  <use href="missing.svg#a"/>
  <text font-family="Missing" y="10">a</text>
  <g style="opacity: high"><rect id="target" tabindex="0" width="9" height="9"/></g>)";

LoadedAndDrawn LoadAndDraw(const std::string& script) {
  LoadedAndDrawn result;
  SVGDocument::Settings settings;
  settings.resourceLoader = std::make_unique<EmptyLoader>(result.urls);
  const std::string source = Source(std::string(kWithErrors) + "<script>" + script + "</script>");
  ParseWarningSink sink;
  ParseResult<SVGDocument> document =
      SVGParser::ParseSVG(source, sink, TestOptions(), std::move(settings));
  EXPECT_THAT(document, NoParseError());
  result.urlsOfLoad = result.urls;
  svg::Renderer().draw(document.result(), sink);
  result.warnings = Reasons(sink.warnings());
  return result;
}

TEST_F(DocumentScriptsTest, FocusWhileLoadingKeepsTheWarningsAndLoadsNothing) {
  const LoadedAndDrawn expected = LoadAndDraw("document.getElementById('target').id;");
  EXPECT_THAT(expected.urlsOfLoad, IsEmpty());
  EXPECT_THAT(expected.urls, testing::Contains("missing.png"));
  EXPECT_THAT(expected.warnings, testing::Contains(HasSubstr("not found")));
  EXPECT_THAT(expected.warnings, testing::Contains(HasSubstr("paint server")));

  const LoadedAndDrawn actual = LoadAndDraw(
      "const target = document.getElementById('target');"
      "target.focus();"
      "if (document.activeElement !== target) throw new Error('no focus');");
  EXPECT_THAT(actual.urlsOfLoad, IsEmpty());
  EXPECT_THAT(actual.urls, testing::ElementsAreArray(expected.urls));
  EXPECT_THAT(actual.warnings, testing::ElementsAreArray(expected.warnings));
}

TEST_F(DocumentScriptsTest, FocusSeesChangesOfDisplayAtOnce) {
  const SVGDocument document = parse(WithLog(R"(
    <style id="style"/>
    <g id="group"><rect id="target" class="a" tabindex="0"/></g>
    <script>
      const [style, group, target] = ['style', 'group', 'target'].map(
          id => document.getElementById(id));
      function check(name) {
        target.focus();
        log(name + ' ' + (document.activeElement === target));
        target.blur();
      }
      check('start');
      group.setAttribute('display', 'none');
      check('attribute');
      group.removeAttribute('display');
      check('without attribute');
      style.textContent = '.a { display: none }';
      check('rule');
      target.setAttribute('class', 'b');
      check('other class');
      style.textContent = 'g { display: var(--d) } svg { --d: none }';
      check('variable');
      group.setAttribute('style', '--d: inline');
      check('other variable');
    </script>)"));
  EXPECT_THAT(warnings, IsEmpty());
  EXPECT_EQ(Log(document),
            "start true;attribute false;without attribute true;rule false;other class true;"
            "variable false;other variable true;");
}

TEST_F(DocumentScriptsTest, DrawAfterAScriptResizesAChildMatchesANewDocument) {
  // The group turns around a corner of its bounds, which change with the width of the child.
  const auto source = [](std::string_view width) {
    return Source(R"svg(<g style="transform-box: fill-box; transform-origin: 100% 0;
                                  transform: rotate(30deg)">
                          <rect x="10" y="20" width="8" height="8" fill="orange"/>
                          <rect id="child" x="22" y="20" height="8" fill="teal" width=")svg" +
                      std::string(width) + R"svg("/></g>
                        <script>
                          document.getElementById('root').addEventListener('click', () => {
                            document.getElementById('child').setAttribute('width', '24');
                          });
                        </script>)svg",
                  "width=\"64\" height=\"64\"");
  };
  const auto draw = [](svg::Renderer& renderer, SVGDocument& document) {
    renderer.draw(document);
    return renderer.takeSnapshot();
  };
  svg::Renderer expectedRenderer;
  SVGDocument expectedDocument = parse(source("24"));
  const svg::RendererBitmap expected = draw(expectedRenderer, expectedDocument);

  svg::Renderer renderer;
  SVGDocument document = parse(source("8"));
  ASSERT_THAT(editor::tests::IdentityMismatchCount(draw(renderer, document), expected,
                                                   "script_resizes_child_premise"),
              Gt(0))
      << "Premise: the width changes the picture";
  Send(document, "root", "click");

  editor::tests::CompareBitmapToBitmap(draw(renderer, document), expected, "script_resizes_child",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST_F(DocumentScriptsTest, DrawAfterFocusShowsTheChangedDocument) {
  const auto source = [](std::string_view color, std::string_view display) {
    return Source("<style id=\"style\">rect { fill: " + std::string(color) +
                      " }</style><rect id=\"target\" tabindex=\"0\" width=\"8\" height=\"8\"/>"
                      "<circle id=\"circle\" r=\"3\" display=\"" +
                      std::string(display) + "\"/>",
                  "width=\"8\" height=\"8\"");
  };
  const auto draw = [](svg::Renderer& renderer, SVGDocument& document) {
    renderer.draw(document);
    return renderer.takeSnapshot().pixels;
  };
  svg::Renderer expectedRenderer;
  SVGDocument expectedDocument = parse(source("lime", "inline"));
  const std::vector<uint8_t> expected = draw(expectedRenderer, expectedDocument);

  svg::Renderer renderer;
  SVGDocument document = parse(source("red", "none"));
  ASSERT_FALSE(draw(renderer, document) == expected);
  ASSERT_TRUE(document.getElementById("style")->setTextContent("rect { fill: lime }").has_value());
  document.getElementById("target")->focus();
  document.getElementById("circle")->setAttribute("display", "inline");
  document.getElementById("target")->blur();
  document.getElementById("target")->focus();
  EXPECT_THAT(document.getElementById("target"), Optional(document.activeElement()));

  EXPECT_TRUE(draw(renderer, document) == expected);
}

#endif

}  // namespace
}  // namespace donner::script
