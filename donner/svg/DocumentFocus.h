#pragma once
/// @file

#include <optional>
#include <string_view>

#include "donner/svg/DomEvent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"

namespace donner::svg {

/// Return whether \p document takes input, which depends on its \ref ProcessingMode.
bool AcceptsInput(const SVGDocument& document);

/**
 * Reads and moves the focus of a document. The document keeps the focus, so any number of these can
 * exist for it.
 *
 * The arguments of the functions that send events have to exist until the function returns. Do not
 * pass an object that a listener can destroy.
 *
 * @pre In \ref ThreadingMode::ConcurrentDom, a thread that moves the focus does not hold access to
 * the document.
 */
class DocumentFocus {
public:
  /**
   * Constructor.
   *
   * @param document Document that has the focus.
   * @param input The input that moves the focus, for \ref DomEvent::input. If null, the events that
   *   this object sends are an input of their own.
   */
  explicit DocumentFocus(SVGDocument document, DomEvent::EndFlag input = nullptr);

  DocumentFocus(const DocumentFocus&) = delete;
  DocumentFocus& operator=(const DocumentFocus&) = delete;

  /// Get the element that has the focus, if any. It is always in the document.
  std::optional<SVGElement> element() const;

  /**
   * Find the element that a press on an element gives the focus to: the nearest rendered link or
   * element with a `tabindex`. The root element is one only if it has a `tabindex`.
   *
   * @param pressed Innermost element that was pressed, if any.
   */
  std::optional<SVGElement> targetOfPress(const std::optional<SVGElement>& pressed) const;

  /**
   * Give the focus to an element, as \ref moveTo does. Does nothing if it cannot take the focus.
   *
   * @param next Element to give the focus to.
   * @return Whether \p next has the focus now. A listener can have moved it on.
   */
  bool give(const SVGElement& next);

  /**
   * Move the focus and send `blur`, `focusout`, `focus` and `focusin`. Does nothing if \p next
   * already has it.
   *
   * @param next Element to give the focus to, or empty to take it away.
   */
  void moveTo(const std::optional<SVGElement>& next);

  /**
   * Take the focus away from an element and send it `blur` and `focusout`. Does nothing if the
   * element does not have the focus.
   *
   * @param previous Element to take the focus from.
   * @param next Element that gets the focus afterwards, if any.
   */
  void takeFrom(const SVGElement& previous, const std::optional<SVGElement>& next = std::nullopt);

private:
  /// Return whether an element can take the focus now.
  bool canTake(const SVGElement& element) const;

  /// Send one event to \p element. \p related is the other end of the move.
  void send(std::string_view type, const SVGElement& element, bool bubbles,
            const std::optional<SVGElement>& related);

  SVGDocument document_;
  DomEvent::EndFlag input_;  ///< Null to use \ref end_.
  DomEvent::EndSignal end_;  ///< Ends the input of this object.
};

}  // namespace donner::svg
