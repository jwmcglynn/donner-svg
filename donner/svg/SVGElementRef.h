#pragma once
/// @file

#include <cstddef>
#include <span>
#include <vector>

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
 * removed element can stay in memory as long as the document.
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
   * Find the removed trees that nothing but \p refs keeps, neither an \ref SVGElement nor another
   * reference. An element that was never inserted counts as removed. A tree that contains the root
   * element of the document is never part of the result, because the document keeps it.
   *
   * @param document Document of the elements.
   * @param refs References that were not released.
   * @return For each tree, the indexes in \p refs of the references to its elements.
   */
  static std::vector<std::vector<std::size_t>> RemovedTreesKeptOnlyBy(
      const SVGDocument& document, std::span<const SVGElementRef* const> refs);

private:
  components::NodeExternalRefState* state_ = nullptr;
  Entity entity_ = entt::null;
};

}  // namespace donner::svg
