#pragma once
/// @file

#include <cstddef>
#include <optional>

#include "donner/base/Length.h"
#include "donner/script/ClassBuilder.h"
#include "donner/script/DomAnimatedValues.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "donner/script/ScriptLists.h"
#include "donner/svg/SVGElement.h"
#include "quickjs.h"

namespace donner::script {

/// Getter of a property such as `text.x`, which is an `SVGAnimatedLengthList`, or of `text.rotate`,
/// which is an `SVGAnimatedNumberList`.
template <ListAttribute kAttribute>
JSValue GetAnimatedList(DomCall& call) {
  return GetAttributeObject(call,
                            kAttribute == ListAttribute::Rotate ? ElementView::AnimatedNumberList
                                                                : ElementView::AnimatedLengthList,
                            static_cast<std::size_t>(kAttribute));
}

/// Get the item that the function was called on, with its current value. Returns null, without
/// throwing, if it is not an item of this kind.
ScriptListItem* ThisListItem(DomCall& call, ListItemKind kind);

/// Whether the item belongs to `animVal`. A detached item can always be changed.
bool IsReadOnly(const ScriptListItem& item);

/// Get the element of an item, or nothing if the item is detached.
std::optional<svg::SVGElement> ElementOfItem(DomCall& call, const ScriptListItem& item);

/// Change an item, and the attribute if the item is not detached. Returns the result of the
/// function.
JSValue WriteListItem(DomCall& call, ScriptListItem& item, const Lengthd& value);

/// Get the functions that give `SVGLengthList` or `SVGNumberList` a property for each index.
JSClassExoticMethods& ListIndexes(ListItemKind kind);

/// Create the classes of the lists, and `SVGNumber`.
void AddListClasses(ClassBuilder& builder);

}  // namespace donner::script
