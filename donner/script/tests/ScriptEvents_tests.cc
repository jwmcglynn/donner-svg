#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/script/tests/DomBindingsTestUtils.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGAnimationElement.h"

using testing::ElementsAre;
using testing::Eq;
using testing::HasSubstr;
using testing::IsEmpty;

namespace donner::script {
namespace {

class ScriptEventsTest : public DomBindingsTest {
protected:
  void SetUp() override { load(); }

  /// Load a document in which `rect` is in `group`. Scripts can use both names, and `log` to
  /// record values for \ref log.
  void load(ScriptOptions options = TestOptions()) {
    document = Parse(R"(<g id="group"><rect id="rect"/></g>)");
    bindings = DomBindings::Create(*document, std::move(options), [this](const ScriptError& error) {
      errors.push_back(error.message);
    });
    ASSERT_THAT(bindings, testing::NotNull());
    ASSERT_THAT(
        run("const rect = document.getElementById('rect');"
            "const group = document.getElementById('group');"
            "const entries = []; const log = (...values) => entries.push(values.join(' '));"),
        Eq(std::nullopt));
  }

  std::string log() { return evaluate("entries.join(', ')"); }

  svg::SVGElement rect() { return document->querySelector("#rect").value(); }

  /// Send an event from C++. Returns whether the default action was not prevented.
  bool send(std::string_view type, svg::DomEventInit init = {.bubbles = true, .cancelable = true}) {
    svg::DomEvent event(type, std::move(init));
    return rect().dispatchEvent(event).value();
  }

  std::vector<std::string> errors;
};

TEST_F(ScriptEventsTest, ListenersRunInTheOrderOfTheDom) {
  run(R"(
    for (const [name, target] of [['document', document], ['group', group], ['rect', rect]]) {
      target.addEventListener('click', e => log(name, 'up', e.eventPhase));
      target.addEventListener('click', e => log(name, 'down', e.eventPhase), true);
    })");
  send("click");
  EXPECT_THAT(log(), Eq("document down 1, group down 1, rect down 2, rect up 2, group up 3, "
                        "document up 3"));
}

TEST_F(ScriptEventsTest, RemovingAListenerReadsOnlyTheCaptureOption) {
  EXPECT_THAT(run("const read = [];"
                  "const options = { get capture() { read.push('capture'); return true; },"
                  "  get once() { read.push('once'); }, get passive() { read.push('passive'); } };"
                  "const f = () => log('f');"
                  "rect.addEventListener('click', f, options); read.push('remove');"
                  "rect.removeEventListener('click', f, options);"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("read.join()"), Eq("capture,once,passive,remove,capture"));
  send("click");
  EXPECT_THAT(log(), Eq(""));
}

TEST_F(ScriptEventsTest, EventOfAScriptStartsAnAnimation) {
  ASSERT_THAT(
      run("const animation = document.createElementNS('http://www.w3.org/2000/svg', 'animate');"
          "animation.id = 'animation'; animation.setAttribute('attributeName', 'x');"
          "animation.setAttribute('to', '5'); animation.setAttribute('dur', '1s');"
          "animation.setAttribute('begin', 'group.custom'); rect.appendChild(animation);"
          "rect.dispatchEvent(new CustomEvent('custom', {bubbles: true}));"),
      Eq(std::nullopt));
  EXPECT_THAT(errors, IsEmpty());
  std::optional<svg::SVGElement> animation = document->querySelector("#animation");
  ASSERT_THAT(animation.has_value(), Eq(true));
  const auto start = animation->cast<svg::SVGAnimationElement>().getStartTime();
  ASSERT_THAT(start.has_value(), Eq(true));
  EXPECT_THAT(start.value(), Eq(0.0));
}

TEST_F(ScriptEventsTest, EventShowsWhereItIs) {
  run("group.addEventListener('click', function(e) {"
      "log(e.type, e.target === rect, e.currentTarget === group, this === group, e.isTrusted); });"
      "document.addEventListener('click', function(e) {"
      "log(e.currentTarget === document, this === document); });");
  send("click");
  EXPECT_THAT(log(), Eq("click true true true true, true true"));
}

TEST_F(ScriptEventsTest, SameListenerIsAddedOnce) {
  run("const f = () => log('f');"
      "rect.addEventListener('x', f); rect.addEventListener('x', f);"
      "rect.addEventListener('x', f, {capture: true}); rect.addEventListener('y', f);");
  send("x");
  EXPECT_THAT(log(), Eq("f, f"));
}

TEST_F(ScriptEventsTest, RemoveEventListenerNeedsTheSameCapture) {
  run("const f = () => log('f'); rect.addEventListener('x', f);"
      "rect.removeEventListener('x', f, true);");
  send("x");
  EXPECT_THAT(log(), Eq("f"));
  run("rect.removeEventListener('x', f);");
  send("x");
  EXPECT_THAT(log(), Eq("f"));
}

TEST_F(ScriptEventsTest, OnceRunsOnceAndCanBeAddedAgain) {
  run("const f = () => log('f'); rect.addEventListener('x', f, {once: true});");
  send("x");
  send("x");
  EXPECT_THAT(log(), Eq("f"));
  run("rect.addEventListener('x', f, {once: true});");
  send("x");
  EXPECT_THAT(log(), Eq("f, f"));
}

TEST_F(ScriptEventsTest, PreventDefaultReachesTheApplication) {
  EXPECT_TRUE(send("click"));
  run("rect.addEventListener('click', e => {e.preventDefault(); log(e.defaultPrevented)});");
  EXPECT_FALSE(send("click"));
  EXPECT_TRUE(send("click", {.bubbles = true, .cancelable = false}));
  EXPECT_THAT(log(), Eq("true, false"));
}

TEST_F(ScriptEventsTest, KeptEventShowsThatTheApplicationPreventedIt) {
  run("const kept = []; rect.addEventListener('click', e => kept.push(e));"
      "const sent = new Event('click', {bubbles: true, cancelable: true});");
  document->querySelector("#group")->addEventListener(
      "click", [](svg::DomEvent& event) { event.preventDefault(); });
  EXPECT_FALSE(send("click"));
  EXPECT_THAT(evaluate("kept[0].defaultPrevented"), Eq("true"));
  EXPECT_THAT(evaluate("rect.dispatchEvent(sent) + ' ' + sent.defaultPrevented"), Eq("false true"));
}

TEST_F(ScriptEventsTest, EventCannotBeSentAgainBeforeItsDispatchEnds) {
  run("let kept; group.addEventListener('x', e => log('group', e.isTrusted));"
      "rect.addEventListener('x', e => { kept = e; Promise.resolve().then(() => {"
      "  try { group.dispatchEvent(e); } catch (error) { log(error.name); } }); });"
      "rect.addEventListener('x', e => log('rect', e.isTrusted));");
  svg::DomEvent event("x");
  EXPECT_THAT(rect().dispatchEvent(event), testing::Truly([](const auto& r) { return *r; }));
  EXPECT_THAT(log(), Eq("InvalidStateError, rect true"));

  // The dispatch has ended here, but the event still exists.
  EXPECT_THAT(run("group.dispatchEvent(kept);"), Eq(std::nullopt));
  EXPECT_THAT(log(), Eq("InvalidStateError, rect true, group false"));
}

/// The application sends the same event twice, and a script sends its object in between.
TEST_F(ScriptEventsTest, EventOfTheApplicationCanBeSentTwice) {
  run("let kept; rect.addEventListener('x', e => { kept = e; }, {once: true});"
      "const again = () => {"
      "  try { group.dispatchEvent(kept); } catch (error) { log(error.name); } };");
  svg::DomEvent event("x", {.cancelable = true});
  EXPECT_THAT(rect().dispatchEvent(event), testing::Truly([](const auto& r) { return *r; }));
  EXPECT_THAT(run("again();"), Eq(std::nullopt));
  EXPECT_THAT(log(), Eq(""));

  // The first listener is not a script, so the object does not yet have the values of this
  // dispatch.
  rect().addEventListener(
      "x", [this](svg::DomEvent&) { EXPECT_THAT(run("again();"), Eq(std::nullopt)); });
  run("rect.addEventListener('x', e => { again(); Promise.resolve().then(again);"
      "  e.preventDefault(); log(e === kept, e.defaultPrevented); });");
  EXPECT_THAT(rect().dispatchEvent(event), testing::Truly([](const auto& r) { return !*r; }));
  EXPECT_THAT(log(), Eq("InvalidStateError, InvalidStateError, true true, InvalidStateError"));
}

/// While a script sends the object, the application sends the event that the object came from.
TEST_F(ScriptEventsTest, ObjectCanBelongToTwoEventsAtOnce) {
  run("let kept; rect.addEventListener('x', e => { kept = e; });");
  svg::DomEvent event("x", {.cancelable = true});
  EXPECT_TRUE(rect().dispatchEvent(event).has_value());
  document->querySelector("#group")->addEventListener("x", [&](svg::DomEvent& sent) {
    sent.preventDefault();
    EXPECT_THAT(run("log(kept.defaultPrevented);"), Eq(std::nullopt));
    EXPECT_TRUE(rect().dispatchEvent(event).has_value());
    EXPECT_THAT(run("try { rect.dispatchEvent(kept); } catch (error) { log(error.name); }"),
                Eq(std::nullopt));
  });
  run("log(group.dispatchEvent(kept));");
  EXPECT_THAT(log(), Eq("true, InvalidStateError, false"));
}

TEST_F(ScriptEventsTest, PassiveListenerCannotPreventDefault) {
  run("rect.addEventListener('wheel', e => e.preventDefault(), {passive: true});");
  EXPECT_TRUE(send("wheel"));
}

TEST_F(ScriptEventsTest, StopPropagation) {
  run("rect.addEventListener('a', e => {e.stopPropagation(); log(1)});"
      "rect.addEventListener('a', () => log(2)); group.addEventListener('a', () => log(3));"
      "rect.addEventListener('b', e => {e.stopImmediatePropagation(); log(4)});"
      "rect.addEventListener('b', () => log(5)); group.addEventListener('b', () => log(6));");
  send("a");
  send("b");
  EXPECT_THAT(log(), Eq("1, 2, 4"));
}

TEST_F(ScriptEventsTest, HandleEventObject) {
  run("const o = {name: 'o', handleEvent(e) { log(this.name, e.type); }};"
      "rect.addEventListener('x', o);");
  send("x");
  EXPECT_THAT(log(), Eq("o x"));
}

TEST_F(ScriptEventsTest, AllListenersGetTheSameObject) {
  run("let kept; rect.addEventListener('x', e => {e.note = 'hello'; kept = e});"
      "group.addEventListener('x', e => log(e.note, e === kept));");
  send("x");
  EXPECT_THAT(log(), Eq("hello true"));
  EXPECT_THAT(evaluate("[kept.type, kept.target === rect, kept.currentTarget, kept.eventPhase]"),
              Eq("x,true,,0"));
}

TEST_F(ScriptEventsTest, TwoEventsGetDifferentObjects) {
  run("const all = []; rect.addEventListener('x', e => all.push(e));");
  send("x");
  send("x");
  EXPECT_THAT(evaluate("all[0] === all[1]"), Eq("false"));
}

TEST_F(ScriptEventsTest, KeptEventCannotChangeAnything) {
  run("let kept; rect.addEventListener('x', e => {kept = e});");
  send("x");
  EXPECT_THAT(run("kept.preventDefault(); kept.stopPropagation();"
                  "kept.stopImmediatePropagation();"),
              Eq(std::nullopt));
}

TEST_F(ScriptEventsTest, ExceptionEndsOnlyItsListener) {
  run("rect.addEventListener('x', () => {throw new Error('first')});"
      "rect.addEventListener('x', () => log('second'));"
      "rect.addEventListener('x', {});");
  send("x");
  EXPECT_THAT(log(), Eq("second"));
  EXPECT_THAT(errors, ElementsAre(HasSubstr("first"), HasSubstr("handleEvent")));
}

TEST_F(ScriptEventsTest, PointerEventFromTheApplication) {
  run("rect.addEventListener('pointerdown', e => log(e instanceof PointerEvent, e.clientX, "
      "e.clientY, e.button, e.buttons, e.shiftKey, e.ctrlKey, e.pointerId, e.pointerType, "
      "e.isPrimary, e.detail));");
  send("pointerdown", {.pointer = svg::DomPointerData{.clientPosition = Vector2d(1.5, 2),
                                                      .pointerId = 7,
                                                      .pointerType = "pen",
                                                      .button = 2,
                                                      .buttons = 3,
                                                      .detail = 1,
                                                      .shiftKey = true}});
  EXPECT_THAT(log(), Eq("true 1.5 2 2 3 true false 7 pen true 1"));
}

TEST_F(ScriptEventsTest, ClassesOfEventsFromTheApplication) {
  run("for (const type of ['click', 'auxclick', 'contextmenu', 'mousedown', 'dblclick', 'wheel',"
      "  'focusin', 'custom'])"
      "rect.addEventListener(type, e => log(e.constructor.name));");
  const svg::DomEventInit pointer = {.pointer = svg::DomPointerData()};
  send("click", pointer);
  send("auxclick", pointer);
  send("contextmenu", pointer);
  send("mousedown", pointer);
  send("dblclick", pointer);
  send("wheel", pointer);
  send("focusin", {.relatedTarget = rect()});
  send("custom");
  EXPECT_THAT(log(),
              Eq("PointerEvent, PointerEvent, PointerEvent, MouseEvent, MouseEvent, WheelEvent, "
                 "FocusEvent, Event"));
}

TEST_F(ScriptEventsTest, ScriptSendsAnEvent) {
  run("group.addEventListener('ping', e => {"
      "log(e.type, e.target === rect, e.isTrusted, e.detail.a, e === sent); e.preventDefault()});"
      "const sent = new CustomEvent('ping', {bubbles: true, cancelable: true, detail: {a: 5}});"
      "log(rect.dispatchEvent(sent), sent.defaultPrevented, sent.currentTarget);");
  EXPECT_THAT(log(), Eq("ping true false 5 true, false true "));
}

TEST_F(ScriptEventsTest, ScriptSendsAnEventToTheDocument) {
  run("document.addEventListener('ping', e => log(e.target === document));"
      "document.dispatchEvent(new Event('ping'));");
  EXPECT_THAT(log(), Eq("true"));
}

TEST_F(ScriptEventsTest, EventOfAScriptReachesCpp) {
  std::vector<std::string> types;
  rect().addEventListener("ping", [&](svg::DomEvent& event) {
    types.emplace_back(std::string_view(event.type()));
    event.preventDefault();
  });
  EXPECT_THAT(evaluate("rect.dispatchEvent(new Event('ping', {cancelable: true}))"), Eq("false"));
  EXPECT_THAT(types, ElementsAre("ping"));
}

TEST_F(ScriptEventsTest, EventCannotBeSentWhileItIsSent) {
  run("rect.addEventListener('x', e => {"
      "try { rect.dispatchEvent(e) } catch (error) { log(error.name) }});"
      "const e = new Event('x'); rect.dispatchEvent(e);");
  send("x");
  EXPECT_THAT(log(), Eq("InvalidStateError, InvalidStateError"));
  EXPECT_THAT(evaluate("rect.dispatchEvent(e)"), Eq("true"));
}

TEST_F(ScriptEventsTest, FlagsThatAreSetBeforeSending) {
  run("rect.addEventListener('x', () => log('x'));"
      "const e = new Event('x', {cancelable: true}); e.preventDefault(); e.stopPropagation();"
      "log(rect.dispatchEvent(e)); log(rect.dispatchEvent(e));");
  EXPECT_THAT(log(), Eq("false, x, false"));
}

TEST_F(ScriptEventsTest, Constructors) {
  EXPECT_THAT(evaluate("[new Event('a').bubbles, new Event('a', {bubbles: 1}).bubbles]"),
              Eq("false,true"));
  EXPECT_THAT(evaluate("(e => [e.clientX, e.button, e.detail, e.altKey, e.relatedTarget === rect])"
                       "(new MouseEvent('m', {clientX: 1.5, button: 2, detail: 3, altKey: true, "
                       "relatedTarget: rect}))"),
              Eq("1.5,2,3,true,true"));
  EXPECT_THAT(evaluate("(e => [e.pointerId, e.pointerType, e.isPrimary])"
                       "(new PointerEvent('p', {pointerId: 4, pointerType: 'pen'}))"),
              Eq("4,pen,false"));
  EXPECT_THAT(evaluate("(e => [e.deltaX, e.deltaY, e.deltaMode])"
                       "(new WheelEvent('w', {deltaX: -1, deltaY: 2}))"),
              Eq("-1,2,0"));
  EXPECT_THAT(evaluate("new CustomEvent('c').detail"), Eq("null"));
  EXPECT_THAT(evaluate("(e => [e instanceof TimeEvent, e instanceof Event, e.detail,"
                       " e.view === null, e.bubbles, e.cancelable])"
                       "(new TimeEvent('beginEvent', {detail: 2}))"),
              Eq("true,true,2,true,false,false"));
  EXPECT_THAT(evaluate("new TimeEvent('endEvent').detail"), Eq("0"));
}

TEST_F(ScriptEventsTest, TimeEventFromApplicationAndWrongReceiver) {
  run("for (const type of ['beginEvent', 'repeatEvent', 'custom'])"
      "  rect.addEventListener(type, e => log(e.constructor.name,"
      "    e.detail === undefined ? 'undef' : e.detail, e.view === null, e.isTrusted));");
  send("beginEvent", {.timeDetail = 0});
  send("repeatEvent", {.timeDetail = 4});
  send("custom");
  EXPECT_THAT(log(), Eq("TimeEvent 0 true true, TimeEvent 4 true true, Event undef false true"));
  EXPECT_THAT(
      evaluate("Object.getOwnPropertyDescriptor(TimeEvent.prototype, 'view').get.call(rect)"),
      HasSubstr("TypeError"));
}

TEST_F(ScriptEventsTest, SetTimeDoesNotDropAnimationEventsWhileHoldingAccess) {
  document = Parse(R"(<rect width="10" height="10">)"
                   R"(<animate id="anim" attributeName="x" from="0" to="10" begin="0s" dur="1s"/>)"
                   R"(</rect>)");
  document->setThreadingMode(svg::ThreadingMode::ConcurrentDom);
  bindings = DomBindings::Create(*document, TestOptions(), [this](const ScriptError& error) {
    errors.push_back(error.message);
  });
  ASSERT_THAT(bindings, testing::NotNull());
  ASSERT_THAT(run("const entries = [];"
                  "document.getElementById('anim').addEventListener('beginEvent',"
                  "  e => entries.push(e.type + ' ' + e.detail));"),
              Eq(std::nullopt));
  {
    const svg::DocumentWriteAccess access = document->writeAccess();
    EXPECT_THAT(bindings->setTime(std::chrono::seconds(0)), Eq(std::nullopt));
  }
  EXPECT_THAT(log(), Eq(""));
  EXPECT_THAT(bindings->setTime(std::chrono::seconds(0)), Eq(std::nullopt));
  EXPECT_THAT(log(), Eq("beginEvent 0"));
  EXPECT_THAT(errors, IsEmpty());
}

TEST_F(ScriptEventsTest, DerivedClass) {
  run("class Mine extends Event { get mine() { return 'mine ' + this.type } }"
      "rect.addEventListener('x', e => log(e.mine)); rect.dispatchEvent(new Mine('x'));");
  EXPECT_THAT(log(), Eq("mine x"));
}

TEST_F(ScriptEventsTest, WrongArguments) {
  for (const char* code :
       {"rect.addEventListener('x')", "rect.addEventListener('x', 1)", "Event('x')", "new Event()",
        "new Event('x', 1)", "new MouseEvent('x', {clientX: NaN})", "rect.dispatchEvent({})",
        "rect.addEventListener.call({}, 'x', () => 0)",
        "Object.getOwnPropertyDescriptor(Event.prototype, 'type').get.call(rect)",
        "Object.getOwnPropertyDescriptor(MouseEvent.prototype, 'button').get.call(new Event('x'))",
        "Object.getOwnPropertyDescriptor(Element.prototype, 'id').get.call(new Event('x'))"}) {
    SCOPED_TRACE(code);
    EXPECT_THAT(evaluate(code), HasSubstr("TypeError"));
  }
  EXPECT_THAT(run("rect.addEventListener('x', null)"), Eq(std::nullopt));
}

TEST_F(ScriptEventsTest, ListenerCanRemoveItsElement) {
  run("rect.addEventListener('x', () => {rect.remove(); log('rect')});"
      "group.addEventListener('x', () => log('group'));");
  send("x");
  EXPECT_THAT(log(), Eq("rect, group"));
}

TEST_F(ScriptEventsTest, RemovedElementWithAListenerIsFreed) {
  const std::size_t before = document->elementCount();
  run("(() => { const e = document.createElementNS('http://www.w3.org/2000/svg', 'g');"
      "e.addEventListener('x', () => e.remove()); })();");
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(before));
}

TEST_F(ScriptEventsTest, EventThatWasSentDoesNotKeepElements) {
  const std::size_t before = document->elementCount();
  run("(() => { const e = document.createElementNS('http://www.w3.org/2000/svg', 'g');"
      "e.addEventListener('x', event => { event.self = event }); "
      "e.dispatchEvent(new Event('x')); })();");
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(before));
}

TEST_F(ScriptEventsTest, DestroyingTheBindingsRemovesTheListeners) {
  run("rect.addEventListener('click', e => e.preventDefault());"
      "document.addEventListener('click', e => e.preventDefault());");
  bindings.reset();
  EXPECT_TRUE(send("click"));
}

TEST_F(ScriptEventsTest, LimitInAListenerEndsTheEngine) {
  run("rect.addEventListener('x', () => {while (true);});"
      "rect.addEventListener('x', e => e.preventDefault());");
  EXPECT_TRUE(send("x"));
  EXPECT_THAT(errors, ElementsAre("The script takes too long"));
  EXPECT_TRUE(bindings->engine().stopped());
  EXPECT_TRUE(send("x"));
}

/// All listeners of an event share the limits, so adding many of them does not give more.
TEST_F(ScriptEventsTest, ListenersOfOneEventShareTheTimeLimit) {
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 2000;
  load(std::move(options));
  run("for (let i = 0; i < 4; ++i) rect.addEventListener('x', () => {"
      "  for (let j = 0; j < 300; ++j) rect.id; log(i); });");
  // Each listener uses about 600 checks.
  send("x");
  EXPECT_THAT(errors, testing::SizeIs(1));
  EXPECT_THAT(run("1"), IsError(ScriptErrorType::Stopped));
}

TEST_F(ScriptEventsTest, ListenersOfOneEventShareTheWriteLimit) {
  ScriptOptions options = TestOptions();
  options.limits.writtenBytes = 1000;
  load(std::move(options));
  run("rect.addEventListener('x', () => rect.setAttribute('a', 'x'.repeat(600)));");
  send("x");
  send("x");
  EXPECT_THAT(errors, IsEmpty());
  run("rect.addEventListener('x', () => rect.setAttribute('b', 'x'.repeat(600)));");
  send("x");
  EXPECT_THAT(errors, testing::SizeIs(1));
  EXPECT_THAT(run("1"), IsError(ScriptErrorType::Stopped));
}

TEST_F(ScriptEventsTest, SendingAnEventAgainStartsNewLimits) {
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 1000;
  options.limits.writtenBytes = 1000;
  load(std::move(options));
  // Uses about 600 checks.
  run("rect.addEventListener('x', () => {"
      "  for (let j = 0; j < 300; ++j) rect.id; rect.setAttribute('a', 'x'.repeat(600)); });");
  svg::DomEvent event("x");
  for (int i = 0; i < 5; ++i) {
    EXPECT_TRUE(rect().dispatchEvent(event).has_value());
  }
  EXPECT_THAT(errors, IsEmpty());
}

TEST_F(ScriptEventsTest, EventsOfOnePointerInputShareTheLimits) {
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 2000;
  load(std::move(options));
  // Each listener uses about 600 checks. Moving onto the rect sends an event to it and to its
  // group, and moving away sends none of these.
  run("rect.setAttribute('width', 10); rect.setAttribute('height', 10);"
      "for (const target of [rect, group])"
      "  target.addEventListener('pointerenter', () => {"
      "    for (let j = 0; j < 300; ++j) rect.id; log('enter'); });");
  svg::DonnerController controller(*document);
  using PointerAction = svg::DonnerController::PointerAction;
  for (int i = 0; i < 3; ++i) {
    controller.dispatchPointerEvent(PointerAction::Move, Vector2d(5, 5));
    controller.dispatchPointerEvent(PointerAction::Move, Vector2d(50, 50));
  }
  EXPECT_THAT(errors, IsEmpty());
  EXPECT_THAT(log(), Eq("enter, enter, enter, enter, enter, enter"));

  run("for (const target of [rect, group]) target.addEventListener('mouseenter', () => {"
      "  for (let j = 0; j < 300; ++j) rect.id; });");
  controller.dispatchPointerEvent(PointerAction::Move, Vector2d(5, 5));
  EXPECT_THAT(errors, testing::SizeIs(1));
  EXPECT_THAT(run("1"), IsError(ScriptErrorType::Stopped));
}

TEST_F(ScriptEventsTest, ListenerLimitCountsOnlyExistingListeners) {
  ScriptOptions options = TestOptions();
  options.limits.listeners = 10;
  load(options);
  EXPECT_THAT(run("const svg = 'http://www.w3.org/2000/svg';"
                  "for (let i = 0; i < 50; ++i)"
                  "  document.createElementNS(svg, 'g').addEventListener('x', () => i);"
                  "for (let i = 0; i < 50; ++i) {"
                  "  const f = () => i;"
                  "  rect.addEventListener('x', f); rect.removeEventListener('x', f); }"),
              Eq(std::nullopt));
  EXPECT_THAT(run("for (let i = 0; i < 11; ++i) rect.addEventListener('x', () => i);"),
              IsError(ScriptErrorType::ListenerLimit));
}

TEST_F(ScriptEventsTest, EndlessEventsEndAsAStackOverflow) {
  run("rect.addEventListener('x', () => rect.dispatchEvent(new Event('x')));");
  send("x");
  EXPECT_THAT(errors, testing::Contains(HasSubstr("Maximum call stack size exceeded")));
}

/// Scripts that take the focus. `rect` and `group` can have it, and `log` gets the events for it.
class ScriptFocusTest : public ScriptEventsTest {
protected:
  void SetUp() override { loadFocusable(TestOptions()); }

  void loadFocusable(ScriptOptions options) {
    load(std::move(options));
    ASSERT_THAT(run("for (const e of [rect, group]) e.setAttribute('tabindex', '0');"
                    "const kTypes = ['blur', 'focusout', 'focus', 'focusin'];"
                    "const name = e => e ? e.id || e.tagName : 'none';"),
                Eq(std::nullopt));
  }

  /// Write the events for the focus to \ref log.
  void recordFocus() {
    ASSERT_THAT(run("for (const type of kTypes) document.addEventListener(type,"
                    "  e => log(type, name(e.target)), true);"),
                Eq(std::nullopt));
  }

  std::string activeElement() { return evaluate("name(document.activeElement)"); }
};

TEST_F(ScriptFocusTest, FocusAndBlurMoveTheActiveElement) {
  EXPECT_THAT(evaluate("document.activeElement === document.documentElement"), Eq("true"));
  recordFocus();
  EXPECT_THAT(evaluate("[rect.focus(), document.activeElement === rect]"), Eq(",true"));
  EXPECT_THAT(evaluate("[group.focus(), document.activeElement === group]"), Eq(",true"));
  EXPECT_THAT(log(), Eq("focus rect, focusin rect, blur rect, focusout rect, focus group, "
                        "focusin group"));

  run("entries.length = 0; group.focus(); rect.blur();");
  EXPECT_THAT(log(), Eq(""));
  EXPECT_THAT(evaluate("[group.blur(), name(document.activeElement)]"), Eq(",svg"));
  EXPECT_THAT(log(), Eq("blur group, focusout group"));
}

TEST_F(ScriptFocusTest, EventsHaveTheValuesOfTheStandard) {
  run("for (const type of kTypes) group.addEventListener(type, e => log(e.type, name(e.target),"
      "  name(e.relatedTarget), e instanceof FocusEvent, e.isTrusted, e.bubbles, e.cancelable));"
      "document.documentElement.focus(); group.focus(); rect.focus();");
  EXPECT_THAT(errors, IsEmpty());
  // The events that do not bubble for the rect do not reach the group.
  EXPECT_THAT(log(), Eq("focus group svg true true false false, "
                        "focusin group svg true true true false, "
                        "blur group rect true true false false, "
                        "focusout group rect true true true false, "
                        "focusin rect group true true true false"));
}

TEST_F(ScriptFocusTest, ElementThatCannotTakeTheFocusLeavesItWhereItIs) {
  run("group.focus();");
  recordFocus();
  for (const char* code :
       {"rect.removeAttribute('tabindex'); rect.focus()",
        "rect.setAttribute('tabindex', '0'); rect.setAttribute('display', 'none'); rect.focus()",
        "rect.removeAttribute('display'); rect.remove(); rect.focus()",
        "document.createElementNS('http://www.w3.org/2000/svg', 'a').focus()"}) {
    SCOPED_TRACE(code);
    EXPECT_THAT(run(code), Eq(std::nullopt));
    EXPECT_THAT(activeElement(), Eq("group"));
  }
  EXPECT_THAT(log(), Eq(""));
}

TEST_F(ScriptFocusTest, WrongReceivers) {
  for (const char* code :
       {"SVGElement.prototype.focus.call({})", "SVGElement.prototype.focus.call(document)",
        "SVGElement.prototype.blur.call(undefined)",
        "Object.getOwnPropertyDescriptor(Document.prototype, 'activeElement').get.call(rect)"}) {
    SCOPED_TRACE(code);
    EXPECT_THAT(evaluate(code), HasSubstr("TypeError"));
  }
}

TEST_F(ScriptFocusTest, ScriptAndControllerShareTheFocus) {
  svg::DonnerController controller(*document);
  run("rect.focus();");
  EXPECT_THAT(controller.focusedElement(), testing::Optional(rect()));
  controller.blur();
  EXPECT_THAT(activeElement(), Eq("svg"));
}

TEST_F(ScriptFocusTest, ListenerOfAPressCanMoveTheFocus) {
  run("rect.setAttribute('width', 10); rect.setAttribute('height', 10);"
      "rect.addEventListener('mousedown', e => { e.preventDefault(); group.focus(); });"
      "rect.addEventListener('click', () => rect.focus());");
  recordFocus();
  svg::DonnerController controller(*document);
  using PointerAction = svg::DonnerController::PointerAction;
  controller.dispatchPointerEvent(PointerAction::Down, Vector2d(5, 5));
  EXPECT_THAT(activeElement(), Eq("group"));
  controller.dispatchPointerEvent(PointerAction::Up, Vector2d(5, 5));
  EXPECT_THAT(controller.focusedElement(), testing::Optional(rect()));
  EXPECT_THAT(log(), Eq("focus group, focusin group, blur group, focusout group, focus rect, "
                        "focusin rect"));
  EXPECT_THAT(errors, IsEmpty());
}

TEST_F(ScriptFocusTest, RemovedElementLosesTheFocusWithoutEvents) {
  run("rect.focus();");
  recordFocus();
  run("group.remove();");
  EXPECT_THAT(activeElement(), Eq("svg"));
  run("document.documentElement.appendChild(group);");
  EXPECT_THAT(activeElement(), Eq("svg"));
  EXPECT_THAT(log(), Eq(""));
}

TEST_F(ScriptFocusTest, ElementThatHadTheFocusIsFreed) {
  const std::size_t before = document->elementCount();
  run("(() => { const e = document.createElementNS('http://www.w3.org/2000/svg', 'g');"
      "  e.setAttribute('tabindex', '0'); group.appendChild(e); e.focus();"
      "  log(document.activeElement === e); e.remove(); })();");
  bindings->collectRemovedElements();
  EXPECT_THAT(log(), Eq("true"));
  EXPECT_THAT(document->elementCount(), Eq(before));
}

/// Each listener runs while the focus moves from the rect to the group.
TEST_F(ScriptFocusTest, ListenerCanChangeTheElementsOfTheMove) {
  struct Case {
    const char* target;    ///< Element that has the listener.
    const char* type;      ///< Event to listen for.
    const char* change;    ///< What the listener does.
    const char* expected;  ///< Events after that.
    const char* active;    ///< Element that has the focus at the end.
  };
  constexpr auto kCases = std::to_array<Case>({
      {"rect", "blur", "circle.remove()", "blur rect, focusout rect", "svg"},
      {"rect", "blur", "circle.setAttribute('display', 'none')", "blur rect, focusout rect", "svg"},
      {"rect", "focusout", "circle.removeAttribute('tabindex')", "blur rect, focusout rect", "svg"},
      // The focusout event does not reach the document.
      {"rect", "blur", "rect.remove()", "blur rect, focus circle, focusin circle", "circle"},
      {"rect", "blur", "circle.remove(); group.appendChild(circle)",
       "blur rect, focusout rect, focus circle, focusin circle", "circle"},
      {"rect", "blur", "group.focus()", "blur rect, focus group, focusin group, focusout rect",
       "group"},
      {"circle", "focus", "circle.remove()", "blur rect, focusout rect, focus circle", "svg"},
      {"circle", "focus", "circle.blur()",
       "blur rect, focusout rect, focus circle, blur circle, focusout circle", "svg"},
      {"circle", "focusin", "document.documentElement.replaceChild(rect, group)",
       "blur rect, focusout rect, focus circle, focusin circle", "svg"},
  });
  for (const Case& test : kCases) {
    SCOPED_TRACE(std::string(test.target) + " " + test.type + ": " + test.change);
    loadFocusable(TestOptions());
    run("const circle = document.createElementNS(rect.namespaceURI, 'circle');"
        "circle.id = 'circle'; circle.setAttribute('tabindex', '0'); group.appendChild(circle);"
        "rect.focus();");
    recordFocus();
    run(std::string(test.target) + ".addEventListener('" + test.type + "', () => { " + test.change +
        "; }, {once: true}); circle.focus();");
    EXPECT_THAT(errors, IsEmpty());
    EXPECT_THAT(log(), Eq(test.expected));
    EXPECT_THAT(activeElement(), Eq(test.active));
  }
}

TEST_F(ScriptFocusTest, EndlessFocusEndsAsAStackOverflow) {
  // Each call computes the styles again, because the listener changes the document.
  run("let count = 0;"
      "rect.addEventListener('focus', () => { rect.setAttribute('x', ++count); group.focus(); });"
      "group.addEventListener('focus', () => { rect.setAttribute('x', ++count); rect.focus(); });");
  EXPECT_THAT(run("rect.focus();"), Eq(std::nullopt));
  EXPECT_THAT(errors, testing::Contains(HasSubstr("Maximum call stack size exceeded")));
  EXPECT_THAT(bindings->engine().stopped(), Eq(false));
  EXPECT_THAT(evaluate("count > 1"), Eq("true"));
}

/// Each event sends more events, so the stack alone does not bound their number.
TEST_F(ScriptFocusTest, FocusInEveryListenerEndsAtTheTimeLimit) {
  run("for (const type of kTypes) for (const [target, other] of [[rect, group], [group, rect]])"
      "  target.addEventListener(type, e => {"
      "    if (e.target === target) { other.focus(); target.focus(); } });");
  EXPECT_THAT(run("rect.focus();"), IsError(ScriptErrorType::TimeLimit));
  EXPECT_THAT(bindings->engine().stopped(), Eq(true));

  // The document stays usable.
  bindings.reset();
  document->svgElement().focus();
  EXPECT_THAT(document->activeElement(), Eq(document->svgElement()));
}

TEST_F(ScriptFocusTest, EventsOfOneCallShareTheLimits) {
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 2000;
  loadFocusable(std::move(options));
  // Each listener uses about 600 checks.
  run("const work = () => { for (let j = 0; j < 300; ++j) rect.id; };"
      "rect.addEventListener('blur', work); group.addEventListener('focus', work);");
  for (int i = 0; i < 3; ++i) {
    rect().focus();
    document->querySelector("#group")->focus();
  }
  EXPECT_THAT(errors, IsEmpty());

  run("rect.addEventListener('focusout', work); document.addEventListener('focusin', work);");
  EXPECT_THAT(errors, IsEmpty());
  rect().focus();
  document->querySelector("#group")->focus();
  EXPECT_THAT(errors, testing::SizeIs(1));
  EXPECT_THAT(run("1"), IsError(ScriptErrorType::Stopped));
}

TEST_F(ScriptEventsTest, DocumentCanBeDeletedFirst) {
  run("rect.addEventListener('x', e => e.preventDefault());");
  document.reset();
  EXPECT_THAT(run("rect.removeEventListener('x', () => 0)"), IsError(ScriptErrorType::Exception));
}

}  // namespace
}  // namespace donner::script
