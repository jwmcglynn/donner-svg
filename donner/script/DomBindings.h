#pragma once
/// @file

#include <cstddef>
#include <functional>
#include <memory>

#include "donner/base/Utils.h"
#include "donner/script/ScriptEngine.h"
#include "donner/svg/SVGDocument.h"

namespace donner::script {

class DomObjects;

/**
 * Gives scripts access to the elements of one document, through the global variable `document`.
 *
 * Scripts can find, change, create and remove SVG elements, and listen to events. The names and the
 * errors are those of the DOM standard, with these differences:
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
   * @param onError Called with each error of an event listener, which nothing else reports. It must
   *     not use the engine.
   * @return The bindings, or null if the memory or time limit is too small to start the engine.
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
   * Free the elements that were removed from the document and that neither scripts nor C++ code can
   * reach. This also happens by itself when scripts use much memory.
   */
  void collectRemovedElements();

  /// Number of elements that scripts used and that were not freed.
  std::size_t elementObjectCount() const;

private:
  explicit DomBindings(std::unique_ptr<DomObjects> objects);

  std::unique_ptr<DomObjects> objects_;
  std::unique_ptr<ScriptEngine> engine_;  // INVARIANT: The engine is deleted before the elements.
};

}  // namespace donner::script
