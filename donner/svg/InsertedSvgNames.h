#pragma once
/// @file

#include <functional>
#include <span>

#include "donner/base/DomError.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/Expected.h"

namespace donner::svg::internal {

/// A subtree, and the element that will receive it as a child.
struct SvgInsertion {
  EntityHandle parent;  ///< New parent of \ref root.
  EntityHandle root;    ///< Root element of the subtree.
};

/**
 * Insert subtrees, and keep their SVG elements in the SVG namespace at the new place. Subtrees with
 * a parent outside of the document tree are inserted without a change.
 *
 * An element that is not in the document tree yet gets a prefix that means the SVG namespace at the
 * new place. If there is none, it gets no prefix and declares the default namespace. If it is
 * outside of the SVG namespace and has no prefix, it declares its default namespace where that of
 * the new place would capture it. A subtree that moves within the document tree keeps its names,
 * and its root declares the prefixes of SVG elements that lose their meaning.
 *
 * The names and declarations change before \p insert is called, so that a source view that checks
 * the insertion sees them. They change back if it is refused.
 *
 * @param insertions Subtrees that \p insert inserts.
 * @param insert Inserts the subtrees, or changes nothing and returns an error.
 * @return The error of \p insert, or an \ref DomErrorType::OperationError if the declarations do
 *   not fit into the limits of the document. Nothing has changed after an error.
 */
Expected<void, DomError> InsertAllWithSvgNames(
    std::span<const SvgInsertion> insertions,
    const std::function<Expected<void, DomError>()>& insert);

/// Insert one subtree as \ref InsertAllWithSvgNames does.
/// @param insertion Subtree that \p insert inserts.
/// @param insert Inserts the subtree, or changes nothing and returns an error.
inline Expected<void, DomError> InsertWithSvgNames(
    const SvgInsertion& insertion, const std::function<Expected<void, DomError>()>& insert) {
  return InsertAllWithSvgNames(std::span(&insertion, 1), insert);
}

}  // namespace donner::svg::internal
