#include "donner/svg/ElementFactory.h"

#include <utility>

#include "donner/base/CompileTimeMap.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/ElementTypeComponent.h"

namespace donner::svg::details {

namespace {

/// Tag-name to type-index entries, indexed like \ref AllSVGElements.
template <typename... Types, std::size_t... Indices>
constexpr auto MakeTypeIndexEntries(entt::type_list<Types...>, std::index_sequence<Indices...>) {
  return std::to_array<std::pair<std::string_view, std::size_t>>({{Types::Tag, Indices}...});
}

template <typename... Types>
constexpr auto MakeTypeIndexEntries(entt::type_list<Types...> types) {
  return MakeTypeIndexEntries(types, std::index_sequence_for<Types...>{});
}

/// Whether each type, indexed like \ref AllSVGElements, is experimental.
template <typename... Types>
constexpr std::array<bool, sizeof...(Types)> MakeExperimentalFlags(entt::type_list<Types...>) {
  return {IsExperimentalElement<Types>()...};
}

constexpr auto kExperimentalTypes = MakeExperimentalFlags(AllSVGElements{});

/// The \ref ElementType of each type, indexed like \ref AllSVGElements.
template <typename... Types>
constexpr std::array<ElementType, sizeof...(Types)> MakeElementTypes(entt::type_list<Types...>) {
  return {Types::Type...};
}

constexpr auto kElementTypes = MakeElementTypes(AllSVGElements{});

/// Creator for \p ElementT, or null for a filter element, whose class may not be linked.
template <typename ElementT>
constexpr ElementCreator CoreElementCreator() {
  if constexpr (IsFilterElementFamily(ElementT::Type)) {
    return nullptr;
  } else {
    return [](EntityHandle handle) -> SVGElement {
      return ElementFactory::CreateOn<ElementT>(handle);
    };
  }
}

/// Creators indexed like \ref AllSVGElements.
template <typename... Types>
constexpr std::array<ElementCreator, sizeof...(Types)> MakeCreators(entt::type_list<Types...>) {
  return {CoreElementCreator<Types>()...};
}

}  // namespace

ElementCreator ElementFactory::FindCreator(std::string_view tagName,
                                           bool experimentalElementsEnabled) {
  static constexpr auto kCreators = MakeCreators(AllSVGElements{});
  const std::optional<std::size_t> index = FindType(tagName, experimentalElementsEnabled);
  if (!index.has_value()) {
    return nullptr;
  }
  return IsFilterElementFamily(kElementTypes[*index])
             ? FindFilterElementCreator(kElementTypes[*index])
             : kCreators[*index];
}

bool ElementFactory::IsOmittedElement(const SVGElement& element) {
  const EntityHandle handle = element.unsafeEntityHandle();
  const auto& type = handle.get<components::ElementTypeComponent>();
  if (type.parsedType() != ElementType::Unknown || !type.inSvgNamespace()) {
    return false;
  }
  const std::optional<std::size_t> index =
      FindType(handle.get<donner::components::TreeComponent>().tagName().name,
               /*experimentalElementsEnabled=*/false);
  return index.has_value() && IsFilterElementFamily(kElementTypes[*index]) &&
         FindFilterElementCreator(kElementTypes[*index]) == nullptr;
}

SVGUnknownElement ElementFactory::CreateUnknownOn(EntityHandle handle,
                                                  const xml::XMLQualifiedNameRef& tagName) {
  return SVGUnknownElement::CreateOn(handle, tagName);
}

std::optional<SVGStyleElement> ElementFactory::TryWrapStyle(EntityHandle handle) {
  const auto* type = handle.try_get<components::ElementTypeComponent>();
  return type && type->type() == ElementType::Style ? std::optional(SVGStyleElement(handle))
                                                    : std::nullopt;
}

std::optional<std::size_t> ElementFactory::FindType(std::string_view tagName,
                                                    bool experimentalElementsEnabled) {
  static DONNER_CONSTEXPR_MAP auto kTypeIndices =
      makeCompileTimeMap(MakeTypeIndexEntries(AllSVGElements{}));
  const std::size_t* index = kTypeIndices.find(tagName);
  if (index == nullptr || (kExperimentalTypes[*index] && !experimentalElementsEnabled)) {
    return std::nullopt;
  }
  return *index;
}

}  // namespace donner::svg::details
