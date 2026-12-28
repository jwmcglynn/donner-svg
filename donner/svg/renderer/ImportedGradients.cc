#include "donner/svg/renderer/ImportedGradients.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "donner/svg/SVGDocumentHandle.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/renderer/RenderingContext.h"

namespace donner::svg::components {

namespace {

/// The data and the decoded fragment ID of a reference.
struct GradientKey {
  RcString url;
  RcString id;

  bool operator==(const GradientKey&) const = default;
};

struct GradientKeyHash {
  std::size_t operator()(const GradientKey& key) const {
    const std::hash<RcString> hash{};
    return hash(key.url) * 31 + hash(key.id);
  }
};

struct ImportedGradient {
  Entity copy = entt::null;  //!< The copy, or null if the reference names no gradient.
  std::uint64_t pass = 0;    //!< Pass that last acquired it.
};

/// What an authored string refers to in the current pass.
struct AuthoredReference {
  RcString href;  //!< Keeps the storage that identifies the string.
  Entity copy = entt::null;
};

/// The copies of a document, stored in its registry context.
struct ImportedGradientStore {
  std::unordered_map<GradientKey, ImportedGradient, GradientKeyHash> gradients;
  /// References of the current pass by the address of their characters. Many elements can inherit
  /// one long URL, and this avoids hashing it for each of them.
  std::unordered_map<const char*, AuthoredReference> authored;
  std::uint64_t pass = 1;

  std::optional<Entity> findAuthored(const RcString& href) const {
    const auto it = authored.find(href.data());
    return it != authored.end() && it->second.href.size() == href.size()
               ? std::make_optional(it->second.copy)
               : std::nullopt;
  }

  void rememberAuthored(const RcString& href, Entity copy) {
    RcString shared = href;
    const char* const characters = shared.data();
    // INVARIANT: Only a string that shares its storage is remembered. The characters of a short
    // string are part of the string object, so their address can be reused during the pass.
    if (characters == href.data()) {
      authored.insert_or_assign(characters, AuthoredReference{std::move(shared), copy});
    }
  }
};

std::optional<GradientKey> KeyOf(const Reference& reference) {
  const std::optional<RcString> fragment = reference.dataUrlFragment();
  if (!fragment || fragment->empty() || fragment->size() > Reference::kMaximumHrefBytes) {
    return std::nullopt;
  }
  return GradientKey{reference.dataUrl(), DecodeFragmentId(*fragment)};
}

std::optional<ResolvedReference> ToReference(Registry& registry, Entity copy) {
  return copy != entt::null ? std::make_optional(ResolvedReference{EntityHandle(registry, copy)})
                            : std::nullopt;
}

template <typename Component>
void CopyComponent(const EntityHandle& source, const EntityHandle& copy) {
  if (const auto* component = source.try_get<Component>()) {
    copy.emplace_or_replace<Component>(*component);
  } else {
    copy.remove<Component>();
  }
}

/// Prepare \p document for \p host, and return the gradient with \p id, or a null handle.
EntityHandle PrepareGradient(const Registry& host, Registry& document, const RcString& id) {
  const css::MediaEnvironment media = DocumentMediaEnvironment(host);
  RenderingContext context(document);
  std::ignore = context.setMedia(media.settings, media.viewportSize);
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  context.ensureComputedComponents(disabledSink);

  const Entity gradient = FindAttachedEntityById(document, id);
  return gradient != entt::null && document.all_of<ComputedGradientComponent>(gradient)
             ? EntityHandle(document, gradient)
             : EntityHandle();
}

/// Copy the gradient that \p reference names to \p copy, creating that entity if it is null.
/// Returns null, and destroys \p copy, if there is no such gradient.
Entity ImportGradient(Registry& registry, const Reference& reference, const RcString& id,
                      Entity copy, ParseWarningSink& warningSink) {
  auto* resources = registry.ctx().find<ResourceManagerContext>();
  const std::optional<SVGDocumentHandle> document =
      resources != nullptr ? resources->loadPaintServerDocument(reference, warningSink)
                           : std::nullopt;
  if (document) {
    const DocumentWriteAccess access = (*document)->write();
    if (const EntityHandle source = PrepareGradient(registry, access.registry(), id)) {
      if (copy == entt::null) {
        copy = registry.create();
        // INVARIANT: The copy counts as attached, so a lease on it never collects it as a detached
        // element and never adds this component without write access.
        registry.emplace<NodeLifetimeComponent>(copy).markAttached();
        registry.emplace<ImportedGradientComponent>(copy, reference.href);
      }
      const EntityHandle target(registry, copy);
      CopyComponent<ComputedGradientComponent>(source, target);
      CopyComponent<ComputedLinearGradientComponent>(source, target);
      CopyComponent<ComputedRadialGradientComponent>(source, target);
      CopyComponent<ComputedLocalTransformComponent>(source, target);
      return copy;
    }
  }
  if (copy != entt::null) {
    registry.destroy(copy);
  }
  return entt::null;
}

}  // namespace

void ImportedGradients::BeginPass(Registry& registry) {
  if (auto* store = registry.ctx().find<ImportedGradientStore>()) {
    ++store->pass;
    store->authored.clear();
  }
}

void ImportedGradients::EndPass(Registry& registry) {
  if (auto* store = registry.ctx().find<ImportedGradientStore>()) {
    std::erase_if(store->gradients, [&](const auto& item) {
      const ImportedGradient& gradient = item.second;
      if (gradient.pass == store->pass) {
        return false;
      }
      if (gradient.copy != entt::null) {
        registry.destroy(gradient.copy);
      }
      return true;
    });
  }
}

std::optional<ResolvedReference> ImportedGradients::Acquire(Registry& registry,
                                                            const Reference& reference,
                                                            ParseWarningSink& warningSink) {
  auto* store = registry.ctx().find<ImportedGradientStore>();
  if (store != nullptr) {
    if (const std::optional<Entity> copy = store->findAuthored(reference.href)) {
      return ToReference(registry, *copy);
    }
  }
  const RcString url = reference.url();
  if (!std::string_view(url).starts_with("data:")) {
    return std::nullopt;
  }
  if (store == nullptr) {
    store = &registry.ctx().emplace<ImportedGradientStore>();
  }
  const std::optional<GradientKey> key = KeyOf(reference);
  if (!key) {
    store->rememberAuthored(reference.href, entt::null);
    return std::nullopt;
  }

  ImportedGradient& gradient = store->gradients[*key];
  if (gradient.pass != store->pass) {
    gradient.copy = ImportGradient(registry, reference, key->id, gradient.copy, warningSink);
    gradient.pass = store->pass;
  }
  store->rememberAuthored(reference.href, gradient.copy);
  return ToReference(registry, gradient.copy);
}

std::optional<ResolvedReference> ImportedGradients::Find(Registry& registry,
                                                         const Reference& reference) {
  const auto* store = registry.ctx().find<ImportedGradientStore>();
  if (store == nullptr) {
    return std::nullopt;
  }
  if (const std::optional<Entity> copy = store->findAuthored(reference.href)) {
    return ToReference(registry, *copy);
  }
  const std::optional<GradientKey> key = KeyOf(reference);
  const auto it = key ? store->gradients.find(*key) : store->gradients.end();
  return it != store->gradients.end() ? ToReference(registry, it->second.copy) : std::nullopt;
}

bool ImportedGradients::HasAny(const Registry& registry) {
  const auto* store = registry.ctx().find<ImportedGradientStore>();
  return store != nullptr && !store->gradients.empty();
}

}  // namespace donner::svg::components
