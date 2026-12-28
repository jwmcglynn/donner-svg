#pragma once
/// @file

#include <cstddef>

#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"

namespace donner::svg {

/**
 * Keeps an element alive as an \ref SVGElement does, but not its document.
 *
 * This is for objects that the document itself owns. If they stored an \ref SVGElement, the
 * document would own itself and never be freed. Everything else should use \ref SVGElement.
 *
 * It can be destroyed after the document. If that happens before, call \ref release instead, or a
 * removed element stays in memory until the document frees other removed elements.
 */
class SVGElementRef {
public:
  /**
   * Create a reference to an element.
   *
   * @param element Element to keep alive.
   */
  explicit SVGElementRef(const SVGElement& element);

  /// Destructor. Does not access the document.
  ~SVGElementRef();

  /// Move constructor.
  SVGElementRef(SVGElementRef&& other) noexcept;
  /// Move assignment.
  SVGElementRef& operator=(SVGElementRef&& other) noexcept;

  SVGElementRef(const SVGElementRef&) = delete;
  SVGElementRef& operator=(const SVGElementRef&) = delete;

  /**
   * Get the element.
   *
   * @param document Document of the element.
   */
  SVGElement get(const SVGDocument& document) const;

  /**
   * Drop the reference, and free the element if it was removed and nothing else keeps it.
   *
   * @param document Document of the element.
   */
  void release(const SVGDocument& document);

  /**
   * Get the root of the removed tree that contains the element. An element that was never inserted
   * counts as removed.
   *
   * @param document Document of the element.
   * @return The root, or null if the element is in the document.
   */
  Entity removedRoot(const SVGDocument& document) const;

  /**
   * Count the \ref SVGElement and \ref SVGElementRef objects that refer to a node of a removed
   * tree.
   *
   * @param document Document of the tree.
   * @param removedRoot Result of \ref removedRoot.
   */
  static std::size_t CountInTree(const SVGDocument& document, Entity removedRoot);

private:
  components::NodeExternalRefState* state_ = nullptr;
  Entity entity_ = entt::null;
};

}  // namespace donner::svg
