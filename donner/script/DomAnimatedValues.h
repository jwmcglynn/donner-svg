#pragma once
/// @file

#include <cstddef>
#include <cstdint>

#include "donner/script/ClassBuilder.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "quickjs.h"

namespace donner::script {

/// Attributes that scripts see as an `SVGAnimatedString`.
enum class StringAttribute : std::uint8_t {
  Class,
  Href,  ///< `href`, or `xlink:href` if the element has only that.
  Target,
};

/// Get an object that shows an attribute of the element that the function was called on.
JSValue GetAttributeObject(DomCall& call, ElementView view, std::size_t attribute);

/// Getter of a property such as `className`, which is an `SVGAnimatedString`.
template <StringAttribute kAttribute>
JSValue GetAnimatedString(DomCall& call) {
  return GetAttributeObject(call, ElementView::AnimatedString,
                            static_cast<std::size_t>(kAttribute));
}

/// Create the classes of the objects that show an attribute, for example `SVGAnimatedString`.
void AddAnimatedValueClasses(ClassBuilder& builder);

}  // namespace donner::script
