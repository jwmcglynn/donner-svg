#pragma once
/// @file

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

#include "donner/base/Utils.h"
#include "donner/script/ScriptEngine.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/SVGDocument.h"

namespace donner::script {

class DomObjects;

/**
 * Gives scripts access to the elements of one document, through the global variable `document`.
 *
 * Scripts can find, change, create and remove SVG elements, listen to events and use timers. The
 * names and the errors are those of the DOM standard, with these differences:
 *
 * - Lists of elements, such as `children` and the result of `getElementsByTagName`, are arrays.
 * They do not change when the document changes.
 * - Text and comments are not nodes. `textContent` reads and writes the text of an element.
 * - Only elements in the SVG namespace can be created.
 *
 * This class does not keep the document alive. After the document was deleted, all functions of the
 * DOM throw an exception.
 *
 * Scripts can change the document at any time while they run, also from another thread. In that
 * case, use \ref svg::ThreadingMode::ConcurrentDom, and do not enter the engine while holding
 * access to the document.
 */
class DomBindings {
public:
  /**
   * Create an engine for the scripts of a document.
   *
   * @param document Document that the scripts can change.
   * @param options Settings of the engine.
   * @param onError Called with each error of an event listener or timer, which nothing else
   *     reports. It must not use the engine or run scripts in another way, such as by sending an
   *     event. It runs on the thread that sends the event or sets the time, so it can run on
   *     several threads at once. Also called with the error of \ref ScriptEngine::CheckStack, if
   *     the engine does not start because of it.
   * @return The bindings, or null if the memory or time limit or the stack of this thread is too
   *     small to start the engine.
   */
  static std::unique_ptr<DomBindings> Create(const svg::SVGDocument& document,
                                             ScriptOptions options = {},
                                             std::function<void(const ScriptError&)> onError = {});

  /// Destructor. Removes the event listeners of the scripts. No call of the engine may be active,
  /// and no other thread may be sending an event to the document.
  ~DomBindings();

  DomBindings(const DomBindings&) = delete;
  DomBindings& operator=(const DomBindings&) = delete;

  /// The engine that runs the scripts.
  ScriptEngine& engine() UTILS_LIFETIME_BOUND { return *engine_; }

  /**
   * Set the time of the document, and run the timers and animation frames of the scripts that
   * waited for it. Scripts see the time in `performance.now()` and, unless \ref
   * ScriptOptions::clock is set, in `Date`.
   *
   * Timers never run by themselves. A timer that repeats runs at most once in each call. If the
   * time moves back, only animation frames run. Do not call this from an event listener or from
   * the error handler.
   *
   * @param time Time since the start of the document. A value that is not finite is ignored, and
   *     one above 9e9 seconds counts as that.
   * @return The limit that a script reached, if any. Exceptions go to the error handler.
   */
  std::optional<ScriptError> setTime(std::chrono::duration<double> time);

  /**
   * Get the time for which the next timer waits, so that an application can call \ref setTime then.
   * This is the current time if a script wants to run again as soon as possible, such as for an
   * animation frame.
   *
   * @return Time since the start of the document. Empty if no timer or animation frame waits.
   */
  std::optional<std::chrono::duration<double>> nextTime();

  /**
   * Run the text of an event attribute, such as `onclick`, for an event that is being sent. The
   * script can use the event as `evt` or `event`, and `this` is the element with the attribute. If
   * it returns false, the default action of the event is prevented.
   *
   * @param event The event.
   * @param code Text of the attribute.
   */
  void runEventAttribute(svg::DomEvent& event, std::string_view code);

  /**
   * Free the elements that were removed from the document and that neither scripts nor C++ code can
   * reach. This also happens by itself when scripts use much memory.
   */
  void collectRemovedElements();

  /// Number of elements that scripts used and that were not freed.
  std::size_t elementObjectCount() const;

private:
  explicit DomBindings(std::unique_ptr<DomObjects> objects);

  std::chrono::duration<double> time_{0};  ///< Last time of \ref setTime.
  std::unique_ptr<DomObjects> objects_;
  std::unique_ptr<ScriptEngine> engine_;  // INVARIANT: The engine is deleted before the elements.
  std::atomic<double> lastAnimationTime_;
};

}  // namespace donner::script
