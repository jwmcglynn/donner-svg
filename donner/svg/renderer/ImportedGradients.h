#pragma once
/// @file
/// Gradients of other documents that this document paints with.

#include <optional>

#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/svg/graph/Reference.h"

namespace donner::svg::components {

/// Marks an entity that holds a copy of a gradient of another document. The entity is not an
/// element: it has no type, no attributes and no place in the tree.
struct ImportedGradientComponent {
  RcString href;  //!< An authored reference that names the gradient.
};

/**
 * Copies of the gradients that `fill` and `stroke` reference in other files and in `data:` URLs.
 *
 * The other document is prepared with its own styles, and the computed gradient is copied to
 * an entity of the referencing document. Renderers paint with the copy as with any other gradient,
 * and never need the access of the other document.
 *
 * There is one copy for each URL and fragment ID. Every pass that instantiates the render tree
 * makes the copies that its paint needs, updates each of them once, and removes the others. A
 * changed reference, style, animated value or tree therefore needs no invalidation of its own. A
 * file that becomes available later invalidates the render tree, see
 * \ref ResourceManagerContext::hasMissedPaintServers.
 *
 * A pass admits and prepares each document once, however many of its gradients are used. If the
 * document and the media settings are unchanged, it only looks up the copies.
 */
class ImportedGradients {
public:
  /**
   * Start a pass that instantiates the render tree of \p registry. Each copy is updated the next
   * time that it is acquired.
   *
   * @param registry Registry of the referencing document.
   */
  static void BeginPass(Registry& registry);

  /**
   * Remove the copies that were not acquired since \ref BeginPass.
   *
   * @param registry Registry of the referencing document.
   */
  static void EndPass(Registry& registry);

  /**
   * Load and prepare the documents that the last pass needed and left out, because that can run
   * code of the application, see \ref ResourceManagerContext::deferPaintServerDocument. Call this
   * outside a pass.
   *
   * @param registry Registry of the referencing document.
   * @param warningSink Receives a warning for each document that cannot be used.
   * @return Whether it loaded or prepared any. The pass must then be repeated.
   */
  static bool LoadMissed(Registry& registry, ParseWarningSink& warningSink);

  /**
   * Get the copy of the gradient that \p reference names, making or updating it if this is its
   * first use in the pass.
   *
   * @param registry Registry of the referencing document.
   * @param reference Reference of a `fill` or `stroke`.
   * @param warningSink Receives a warning if the other document cannot be used.
   * @return The copy, or `std::nullopt` if \p reference names no gradient of another document, or
   *   if that document is not available. If a limit refused the document, or an element in it lost
   *   its id, a gradient with \ref
   *   ComputedGradientComponent::contentRefused, since the document may define it.
   */
  static std::optional<ResolvedReference> Acquire(Registry& registry, const Reference& reference,
                                                  ParseWarningSink& warningSink);

  /**
   * Get the copy that \ref Acquire made for \p reference, without loading anything.
   *
   * @param registry Registry of the referencing document.
   * @param reference Reference of a `fill` or `stroke`.
   */
  static std::optional<ResolvedReference> Find(Registry& registry, const Reference& reference);

  /**
   * Whether the last pass of \p registry painted with a reference to another document.
   *
   * @param registry Registry of the referencing document.
   */
  static bool HasAny(const Registry& registry);
};

}  // namespace donner::svg::components
