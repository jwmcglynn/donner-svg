#include "donner/svg/renderer/ImportedGradients.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/svg/SVGDocumentHandle.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/renderer/RenderingContext.h"

namespace donner::svg::components {

namespace {

/// The URL of the document and the decoded fragment ID of a reference.
struct GradientName {
  RcString url;
  RcString id;
};

struct ImportedGradient {
  Entity copy = entt::null;   //!< The copy, or null if the document has no such gradient.
  std::uint64_t pass = 0;     //!< Pass that last acquired it.
  std::uint64_t version = 0;  //!< \ref ImportedDocument::version that it was copied from.
  /// The transform of the copy. Layout removes that component from every entity.
  std::optional<ComputedLocalTransformComponent> transform;
};

/// Another document, and the gradients that are copied from it.
struct ImportedDocument {
  std::optional<SVGDocumentHandle> document;  //!< Empty if the URL cannot be used.
  bool refused = false;                       //!< Whether a limit is the reason for that.
  std::uint64_t pass = 0;                     //!< Pass that last acquired it.
  std::uint64_t version = 0;                  //!< Rises when a gradient in it may have changed.
  std::uint64_t preparations = 0;             //!< See \ref PreparationCount, for \ref version.
  bool lostStylesheet = false;                //!< See \ref HasLostStylesheet, for \ref version.
  std::unordered_map<RcString, ImportedGradient> gradients;  //!< By decoded fragment ID.
};

/// What an authored string refers to in the current pass.
struct AuthoredReference {
  RcString href;  //!< Keeps the storage that identifies the string.
  Entity copy = entt::null;
};

/// The copies of a document, stored in its registry context.
struct ImportedGradientStore {
  std::unordered_map<RcString, ImportedDocument> documents;  //!< By URL.
  /// References of the current pass by the address of their characters. Many elements can inherit
  /// one long URL, and this avoids hashing it for each of them.
  std::unordered_map<const char*, AuthoredReference> authored;
  std::uint64_t pass = 1;
  /// Documents that the current pass could not prepare, see \ref ImportedGradients::LoadMissed.
  std::vector<SVGDocumentHandle> unprepared;
  bool isLoading = false;  //!< Whether \ref ImportedGradients::LoadMissed is running.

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

/// What \p reference names in another document, or `std::nullopt` if it names nothing there.
/// @param reference Reference of a `fill` or `stroke`.
/// @param isFile Whether it is external to its document, see \ref Reference::isExternal.
std::optional<GradientName> NameOf(const Reference& reference, bool isFile) {
  const std::optional<RcString> fragment =
      isFile ? reference.fragment() : reference.dataUrlFragment();
  if (!fragment || fragment->empty() || fragment->size() > Reference::kMaximumHrefBytes) {
    return std::nullopt;
  }
  return GradientName{isFile ? reference.documentUrl() : reference.dataUrl(),
                      DecodeFragmentId(*fragment)};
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

/// How often the styles and the layout of \p document were computed.
std::uint64_t PreparationCount(const Registry& document) {
  const auto* state = document.ctx().find<RenderTreeState>();
  return state != nullptr ? state->counters.fullRebuilds + state->counters.retainedUpdates : 0;
}

/// Whether \p document was prepared with other media settings than \p media.
bool HasOtherMedia(const Registry& document, const css::MediaEnvironment& media) {
  const auto& context = document.ctx().get<SVGDocumentContext>();
  return context.mediaSettings != media.settings || context.mediaViewport != media.viewportSize;
}

/// Whether \ref PrepareDocument has anything to do.
bool NeedsPreparation(const Registry& host, Registry& document) {
  const auto* state = document.ctx().find<RenderTreeState>();
  return state == nullptr || state->needsFullStyleRecompute || state->needsFullRebuild ||
         HasOtherMedia(document, DocumentMediaEnvironment(host)) ||
         !document.view<DirtyFlagsComponent>().empty();
}

/// Compute the styles and the layout of \p document with the media settings of \p host. This does
/// nothing if neither of them changed since the last time.
void PrepareDocument(const Registry& host, Registry& document) {
  const css::MediaEnvironment media = DocumentMediaEnvironment(host);
  RenderingContext context(document);
  if (HasOtherMedia(document, media)) {
    std::ignore = context.setMedia(media.settings, media.viewportSize);
  }
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  context.ensureComputedComponents(disabledSink);
}

/// Call \ref PrepareDocument for \p document outside a pass of \p host. Returns false if that must
/// wait until \p host is not locked.
bool PrepareMissedDocument(const Registry& host, const ResourceManagerContext& hostResources,
                           const SVGDocumentHandle& document) {
  const DocumentWriteAccess access = document->write();
  const auto* resources = access.registry().ctx().find<ResourceManagerContext>();
  // INVARIANT: No parser of the application runs while the host is locked. `RendererDriver` loads
  // the images of the document before it takes the lock.
  if (hostResources.isParserBlockedByWriteAccess() && resources != nullptr &&
      resources->canCallParserForImages()) {
    return false;
  }
  PrepareDocument(host, access.registry());
  return true;
}

/// Whether \p document lost a style sheet to a limit.
bool HasLostStylesheetIn(const std::optional<SVGDocumentHandle>& document) {
  if (!document) {
    return false;
  }
  const DocumentWriteAccess access = (*document)->write();
  return HasLostStylesheet(access.registry());
}

/// Load and prepare the document that \p reference names, once in each pass. What needs code of the
/// application is left to \ref ImportedGradients::LoadMissed.
void UpdateDocument(Registry& registry, const Reference& reference, ImportedGradientStore& store,
                    ImportedDocument& imported, ParseWarningSink& warningSink) {
  auto* resources = registry.ctx().find<ResourceManagerContext>();
  std::optional<SVGDocumentHandle> document =
      resources != nullptr && !resources->deferPaintServerDocument(reference)
          ? resources->loadPaintServerDocument(reference, warningSink)
          : std::nullopt;
  std::uint64_t preparations = 0;
  if (document) {
    const DocumentWriteAccess access = (*document)->write();
    // INVARIANT: A document from the parser of the application can have callbacks too, and the
    // application can change it later. Prepare it only outside a pass, and keep the copies so far.
    if (!resources->svgParseCallbackIsBuiltIn() && NeedsPreparation(registry, access.registry())) {
      store.unprepared.push_back(*document);
      return;
    }
    PrepareDocument(registry, access.registry());
    preparations = PreparationCount(access.registry());
  }
  const bool refused =
      !document && resources != nullptr && resources->isPaintServerDocumentRefused(reference);
  if (document != imported.document || preparations != imported.preparations ||
      refused != imported.refused) {
    ++imported.version;
    imported.refused = refused;
    imported.document = std::move(document);
    imported.preparations = preparations;
    imported.lostStylesheet = HasLostStylesheetIn(imported.document);
  }
}

void DestroyCopy(Registry& registry, ImportedGradient& gradient) {
  if (gradient.copy != entt::null) {
    registry.destroy(gradient.copy);
    gradient.copy = entt::null;
  }
  gradient.transform.reset();
}

/// The entity of \p gradient, created if there is none.
EntityHandle EnsureCopy(Registry& registry, const RcString& href, ImportedGradient& gradient) {
  if (gradient.copy == entt::null) {
    gradient.copy = registry.create();
    // INVARIANT: The copy counts as attached, so a lease on it never collects it as a detached
    // element and never adds this component without write access.
    registry.emplace<NodeLifetimeComponent>(gradient.copy).markAttached();
    registry.emplace<ImportedGradientComponent>(gradient.copy, href);
  }
  return EntityHandle(registry, gradient.copy);
}

/// Make \p gradient the stand-in for a gradient that is not known, because a limit refused its
/// document or its id.
void SetRefused(Registry& registry, const RcString& href, ImportedGradient& gradient) {
  DestroyCopy(registry, gradient);
  auto& computed = EnsureCopy(registry, href, gradient).emplace<ComputedGradientComponent>();
  computed.initialized = true;
  computed.contentRefused = true;
}

/// Copy the gradient \p id of \p imported to the entity of \p gradient, creating that entity if
/// there is none. Destroys it if the document has no such gradient, or makes it a stand-in if an
/// element there lost its id.
void CopyGradient(Registry& registry, const ImportedDocument& imported, const RcString& id,
                  const RcString& href, ImportedGradient& gradient) {
  const std::optional<SVGDocumentHandle>& document = imported.document;
  if (!document) {
    DestroyCopy(registry, gradient);
    return;
  }
  const DocumentWriteAccess access = (*document)->write();
  const EntityHandle source(access.registry(), FindAttachedEntityById(access.registry(), id));
  if (!source || !source.all_of<ComputedGradientComponent>()) {
    if (IsIdLost(access.registry(), id)) {
      SetRefused(registry, href, gradient);
    } else {
      DestroyCopy(registry, gradient);
    }
    return;
  }
  const EntityHandle target = EnsureCopy(registry, href, gradient);
  CopyComponent<ComputedGradientComponent>(source, target);
  if (imported.lostStylesheet) {
    target.get<ComputedGradientComponent>().lacksRefusedValues = true;
  }
  CopyComponent<ComputedLinearGradientComponent>(source, target);
  CopyComponent<ComputedRadialGradientComponent>(source, target);
  const auto* transform = source.try_get<ComputedLocalTransformComponent>();
  gradient.transform = transform != nullptr ? std::make_optional(*transform) : std::nullopt;
}

/// Bring the copy of the gradient \p id up to date with \p document, once in each pass.
void UpdateGradient(Registry& registry, const ImportedDocument& document, const RcString& id,
                    const RcString& href, ImportedGradient& gradient) {
  if (gradient.version != document.version) {
    if (document.refused) {
      SetRefused(registry, href, gradient);
    } else {
      CopyGradient(registry, document, id, href, gradient);
    }
    gradient.version = document.version;
  }
  if (gradient.copy == entt::null) {
    return;
  }
  if (gradient.transform) {
    registry.emplace_or_replace<ComputedLocalTransformComponent>(gradient.copy,
                                                                 *gradient.transform);
  } else {
    registry.remove<ComputedLocalTransformComponent>(gradient.copy);
  }
}

/// Remove the gradients of \p document that were last acquired before \p pass.
void RemoveUnusedGradients(Registry& registry, ImportedDocument& document, std::uint64_t pass) {
  for (auto it = document.gradients.begin(); it != document.gradients.end();) {
    if (it->second.pass == pass) {
      ++it;
    } else {
      DestroyCopy(registry, it->second);
      it = document.gradients.erase(it);
    }
  }
}

}  // namespace

void ImportedGradients::BeginPass(Registry& registry) {
  if (auto* store = registry.ctx().find<ImportedGradientStore>()) {
    ++store->pass;
    store->authored.clear();
    store->unprepared.clear();
  }
  if (auto* resources = registry.ctx().find<ResourceManagerContext>()) {
    resources->beginPaintServerPass();
  }
}

void ImportedGradients::EndPass(Registry& registry) {
  if (auto* store = registry.ctx().find<ImportedGradientStore>()) {
    for (auto it = store->documents.begin(); it != store->documents.end();) {
      RemoveUnusedGradients(registry, it->second, store->pass);
      it = it->second.gradients.empty() ? store->documents.erase(it) : std::next(it);
    }
  }
}

bool ImportedGradients::LoadMissed(Registry& registry, ParseWarningSink& warningSink) {
  auto* store = registry.ctx().find<ImportedGradientStore>();
  auto* resources = registry.ctx().find<ResourceManagerContext>();
  // INVARIANT: A pass that starts while this runs loads nothing itself. This call already does.
  if (store == nullptr || resources == nullptr || store->isLoading) {
    return false;
  }
  std::vector<SVGDocumentHandle> documents = std::exchange(store->unprepared, {});
  const std::vector<Reference> missed = resources->takeMissedPaintServers();
  if (documents.empty() && missed.empty()) {
    return false;
  }
  store->isLoading = true;
  for (const Reference& reference : missed) {
    if (auto document = resources->loadPaintServerDocument(reference, warningSink)) {
      documents.push_back(std::move(*document));
    }
  }
  bool changed = !missed.empty();
  for (const SVGDocumentHandle& document : documents) {
    changed |= PrepareMissedDocument(registry, *resources, document);
  }
  store->isLoading = false;
  if (changed) {
    resources->markPaintServersLoaded();
  }
  return changed;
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
  const bool isFile = reference.isExternal(registry);
  if (!isFile && reference.dataUrl().empty()) {
    return std::nullopt;
  }
  if (store == nullptr) {
    store = &registry.ctx().emplace<ImportedGradientStore>();
  }
  const std::optional<GradientName> name = NameOf(reference, isFile);
  if (!name) {
    store->rememberAuthored(reference.href, entt::null);
    return std::nullopt;
  }

  ImportedDocument& document = store->documents[name->url];
  if (document.pass != store->pass) {
    UpdateDocument(registry, reference, *store, document, warningSink);
    document.pass = store->pass;
  }
  ImportedGradient& gradient = document.gradients[name->id];
  if (gradient.pass != store->pass) {
    UpdateGradient(registry, document, name->id, reference.href, gradient);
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
  const std::optional<GradientName> name = NameOf(reference, reference.isExternal(registry));
  const auto document = name ? store->documents.find(name->url) : store->documents.end();
  if (document == store->documents.end()) {
    return std::nullopt;
  }
  const auto gradient = document->second.gradients.find(name->id);
  return gradient != document->second.gradients.end() ? ToReference(registry, gradient->second.copy)
                                                      : std::nullopt;
}

bool ImportedGradients::HasAny(const Registry& registry) {
  const auto* store = registry.ctx().find<ImportedGradientStore>();
  return store != nullptr && !store->documents.empty();
}

}  // namespace donner::svg::components
