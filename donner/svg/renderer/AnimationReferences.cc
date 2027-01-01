#include "donner/svg/renderer/AnimationReferences.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "donner/base/MathUtils.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/EvaluatedReferenceComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationBaseValue.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/PaintSystem.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowTreeSystem.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/components/text/TextInvalidation.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/renderer/AnimationFilterAttributes.h"
#include "donner/svg/renderer/AnimationPresentation.h"

namespace donner::svg::components {
namespace {

struct CachedAnimationImage {
  std::optional<LoadedImageComponent> loaded;
  uint64_t lastUse = 0;
};

struct DecodedAnimationImages {
  uint64_t generation = 0;
  std::map<RcString, CachedAnimationImage> frames;
};

struct AnimationImageCacheBudget {
  std::size_t keys = 0;
  std::size_t bytes = 0;
  uint64_t nextUse = 1;

  bool admit(std::size_t size) {
    constexpr std::size_t kMaximumKeys = 4096;
    constexpr std::size_t kMaximumBytes = 1024 * 1024;
    if (keys >= kMaximumKeys || size > kMaximumBytes - bytes) {
      return false;
    }
    ++keys;
    bytes += size;
    return true;
  }

  uint64_t touch() { return nextUse++; }
};

void RetainDecodedImage(Registry& registry, Entity entity, const std::optional<RcString>& href) {
  auto* loaded = registry.try_get<LoadedImageComponent>(entity);
  if (!href || !loaded || !loaded->image) {
    return;
  }
  auto& cache = registry.get_or_emplace<DecodedAnimationImages>(entity).frames;
  auto slot = cache.find(*href);
  auto* budget = registry.ctx().find<AnimationImageCacheBudget>();
  if (slot == cache.end()) {
    if (!budget) {
      budget = &registry.ctx().emplace<AnimationImageCacheBudget>();
    }
    if (!budget->admit(href->size())) {
      return;
    }
    slot = cache.emplace(*href, CachedAnimationImage{}).first;
  }
  if (!budget) {
    budget = &registry.ctx().emplace<AnimationImageCacheBudget>();
  }
  slot->second.loaded = std::move(*loaded);
  slot->second.lastUse = budget->touch();
}

void ReuseDecodedImage(Registry& registry, Entity entity, const std::optional<RcString>& href) {
  auto* cache = registry.try_get<DecodedAnimationImages>(entity);
  if (!href || !cache) {
    return;
  }
  auto slot = cache->frames.find(*href);
  if (slot != cache->frames.end() && slot->second.loaded) {
    registry.emplace<LoadedImageComponent>(entity, std::move(*slot->second.loaded));
    slot->second.loaded.reset();
  }
}

void EvictDecodedImagesForMiss(Registry& registry, std::size_t requiredBytes) {
  const auto* familyContext = registry.ctx().find<DocumentResourceFamilyContext>();
  auto* cacheBudget = registry.ctx().find<AnimationImageCacheBudget>();
  if (requiredBytes == 0 || !familyContext || !familyContext->budget || !cacheBudget ||
      familyContext->budget->availableBytes(DocumentResourceFamilyBudget::Kind::DecodedImage) >=
          requiredBytes) {
    return;
  }

  struct Candidate {
    Entity entity;
    RcString href;
    uint64_t lastUse;
  };
  std::vector<Candidate> candidates;
  candidates.reserve(cacheBudget->keys);
  for (auto [candidateEntity, cache] : registry.view<DecodedAnimationImages>().each()) {
    for (const auto& [candidateHref, frame] : cache.frames) {
      if (frame.loaded) {
        candidates.push_back({candidateEntity, candidateHref, frame.lastUse});
      }
    }
  }
  donner::CompactSort(candidates.begin(), candidates.end(),
                      [](const Candidate& a, const Candidate& b) { return a.lastUse < b.lastUse; });

  for (const Candidate& candidate : candidates) {
    if (familyContext->budget->availableBytes(DocumentResourceFamilyBudget::Kind::DecodedImage) >=
        requiredBytes) {
      break;
    }
    auto* cache = registry.try_get<DecodedAnimationImages>(candidate.entity);
    if (!cache) {
      continue;
    }
    auto slot = cache->frames.find(candidate.href);
    if (slot != cache->frames.end()) {
      slot->second.loaded.reset();
    }
  }
}

bool SynchronizeImageCachePolicy(Registry& registry, Entity entity) {
  auto* reclaimer = registry.ctx().find<DecodedImageCacheReclaimer>();
  if (!reclaimer) {
    reclaimer = &registry.ctx().emplace<DecodedImageCacheReclaimer>();
  }
  reclaimer->callback = &EvictDecodedImagesForMiss;
  auto& cache = registry.get_or_emplace<DecodedAnimationImages>(entity);
  const auto& resources = registry.ctx().get<ResourceManagerContext>();
  const bool secure = resources.processingMode() == ProcessingMode::SecureStatic ||
                      resources.processingMode() == ProcessingMode::SecureAnimated;
  if (secure || cache.generation != resources.cacheGeneration()) {
    cache.frames.clear();
    cache.generation = resources.cacheGeneration();
    return false;
  }
  return true;
}

struct PendingReferenceChange {
  ElementType type;
  std::optional<RcString> previous;
  std::optional<RcString> picture;  ///< Reference whose picture an image element has loaded.
  /// Whether the picture of an earlier frame was released, so a loaded one is from this frame.
  bool isPictureReleased = false;
};

struct AuthoredHrefEntry {
  std::optional<xml::XMLQualifiedName> name;
  std::optional<RcString> value;
};

struct AnimationReferenceBackup {
  ElementType type;
  std::optional<RcString> original;
  std::optional<xml::XMLQualifiedName> sourceName;
  std::optional<RcString> source;
  RcString applied;
  std::optional<ShadowTreeComponent> originalUse;
};

std::optional<RcString> RawHref(Registry& registry, Entity entity) {
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(entity);
  return attributes ? attributes->getAttribute("href") : std::nullopt;
}

AuthoredHrefEntry AuthoredHref(Registry& registry, Entity entity) {
  if (auto href = RawHref(registry, entity)) {
    return {xml::XMLQualifiedName("href"), std::move(href)};
  }
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(entity);
  if (!attributes) {
    return {};
  }
  if (auto name = xml::components::FindXLinkAttributeName(registry, entity, *attributes, "href")) {
    const auto value = attributes->getAttribute(*name);
    return {std::move(name), value};
  }
  return {};
}

bool IsDetachedFromDocument(const Registry& registry, Entity entity) {
  const auto* context = registry.ctx().find<SVGDocumentContext>();
  const Entity root = context ? context->rootEntity : entt::null;
  if (root == entt::null) {
    return false;
  }
  Entity current = entity;
  constexpr std::size_t kMaxDepth = 4096;
  for (std::size_t depth = 0; current != entt::null && depth < kMaxDepth; ++depth) {
    if (current == root) {
      return false;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    current = tree ? tree->parent() : entt::null;
  }
  return current == entt::null;
}

bool LostPrefixBindingWhileDetached(const Registry& registry, Entity entity,
                                    const AnimationReferenceBackup& backup) {
  if (!backup.source || !backup.sourceName || backup.sourceName->namespacePrefix.empty() ||
      !IsDetachedFromDocument(registry, entity)) {
    return false;
  }
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(entity);
  if (!attributes || attributes->getAttribute(*backup.sourceName) != backup.source) {
    return false;
  }
  const auto* nsCtx = registry.ctx().find<xml::components::XMLNamespaceContext>();
  if (!nsCtx) {
    return false;
  }
  const std::optional<RcString> uri =
      nsCtx->getNamespaceUri(registry, entity, backup.sourceName->namespacePrefix);
  return !uri.has_value() || uri->empty();
}

std::optional<ElementType> ReferenceTargetType(Registry& registry, Entity entity) {
  const auto* type = registry.try_get<ElementTypeComponent>(entity);
  if (!type || !IsAnimationInSvgNamespace(registry, entity)) {
    return std::nullopt;
  }
  constexpr std::array types = {
      ElementType::Use,     ElementType::LinearGradient, ElementType::RadialGradient,
      ElementType::Pattern, ElementType::Filter,         ElementType::Image,
      ElementType::FeImage, ElementType::TextPath};
  return std::find(types.begin(), types.end(), type->type()) != types.end()
             ? std::optional(type->type())
             : std::nullopt;
}

void InvalidateReference(Registry& registry, Entity entity, ElementType type) {
  EntityHandle handle(registry, entity);
  ShadowTreeSystem().teardownInstances(handle);
  registry.remove<ComputedShadowTreeComponent, ExternalUseComponent, RefusedUseContentComponent,
                  EvaluatedReferenceComponent<PaintSystem>>(entity);
  if (type == ElementType::LinearGradient || type == ElementType::RadialGradient ||
      type == ElementType::Pattern) {
    registry.remove<ShadowTreeComponent>(entity);
  }
  LayoutSystem().invalidate(handle);
  if (type == ElementType::TextPath) {
    const Entity root = InvalidateTextLayout(handle);
    if (root != entt::null) {
      registry.remove<ComputedTextComponent>(root);
    }
  }
}

template <typename Component>
void WriteReference(Registry& registry, Entity entity, const std::optional<RcString>& value) {
  if constexpr (std::is_same_v<decltype(Component::href), RcString>) {
    if (value) {
      registry.get_or_emplace<Component>(entity).href = *value;
    } else if constexpr (std::is_same_v<Component, ImageComponent>) {
      registry.remove<Component>(entity);
    } else if (auto* component = registry.try_get<Component>(entity)) {
      component->href = RcString();
    }
  } else {
    registry.get_or_emplace<Component>(entity).href =
        value ? std::optional(Reference(*value)) : std::nullopt;
  }
}

void SetReference(Registry& registry, Entity entity, ElementType type,
                  const std::optional<RcString>& value) {
  if (!registry.all_of<PendingReferenceChange>(entity)) {
    const std::optional<RcString> previous = AnimationReferenceValue(registry, entity);
    registry.emplace<PendingReferenceChange>(
        entity, PendingReferenceChange{.type = type, .previous = previous, .picture = previous});
  }
  switch (type) {
    case ElementType::Use:
      if (value) {
        auto& shadow = registry.get_or_emplace<ShadowTreeComponent>(entity);
        shadow.setMainHref(*value);
        shadow.setsContextColors = true;
      } else {
        registry.remove<ShadowTreeComponent>(entity);
      }
      break;
    case ElementType::LinearGradient:
    case ElementType::RadialGradient:
      WriteReference<GradientComponent>(registry, entity, value);
      break;
    case ElementType::Pattern: WriteReference<PatternComponent>(registry, entity, value); break;
    case ElementType::Filter: ApplyFilterReference(registry, entity, value); break;
    case ElementType::Image: WriteReference<ImageComponent>(registry, entity, value); break;
    case ElementType::FeImage:
      WriteReference<ImageComponent>(registry, entity, value);
      ApplyFilterReference(registry, entity, value);
      break;
    case ElementType::TextPath: WriteReference<TextPathComponent>(registry, entity, value); break;
    default: break;
  }
}

void RestoreReference(Registry& registry, Entity entity) {
  auto* stored = registry.try_get<AnimationReferenceBackup>(entity);
  if (!stored) {
    return;
  }
  auto backup = std::move(*stored);
  registry.remove<AnimationReferenceBackup>(entity);
  const AuthoredHrefEntry source = AuthoredHref(registry, entity);
  if (source.value != backup.source &&
      (source.value.has_value() || !LostPrefixBindingWhileDetached(registry, entity, backup))) {
    SetReference(registry, entity, backup.type, source.value);
  } else if (AnimationReferenceValue(registry, entity) == std::optional(backup.applied)) {
    SetReference(registry, entity, backup.type, backup.original);
    if (backup.originalUse) {
      registry.emplace_or_replace<ShadowTreeComponent>(entity, *backup.originalUse);
    }
  }
}

bool IsImageReferenceType(ElementType type) {
  return type == ElementType::Image || type == ElementType::FeImage;
}

/// Release the picture of an image unless it is the one of its present reference, and take back the
/// one that an earlier frame kept for that reference.
/// @param registry Document storage with write access held.
/// @param entity Image element.
/// @param change The change of its reference.
/// @param isFromThisFrame Whether the loaded picture is known to be from this frame. A secure mode
///   uses no other one.
void ReplacePicture(Registry& registry, Entity entity, PendingReferenceChange& change,
                    bool isFromThisFrame) {
  const std::optional<RcString> current = AnimationReferenceValue(registry, entity);
  const bool reuseAllowed = SynchronizeImageCachePolicy(registry, entity);
  if (change.picture == current && (reuseAllowed || isFromThisFrame || change.isPictureReleased)) {
    return;
  }
  if (reuseAllowed) {
    RetainDecodedImage(registry, entity, change.picture);
  }
  registry.remove<LoadedImageComponent, LoadedSVGImageComponent, LoadedLottieImageComponent,
                  DeferredDecodedImageComponent>(entity);
  if (reuseAllowed) {
    ReuseDecodedImage(registry, entity, current);
  }
  change.picture = current;
  change.isPictureReleased = true;
  LayoutSystem().invalidate(EntityHandle(registry, entity));
}

/// Whether the next preparation evaluates the animations again.
bool WillRebuildComponents(const Registry& registry) {
  const auto* state = registry.ctx().find<RenderTreeState>();
  return state == nullptr || !state->hasBeenBuilt || state->needsFullRebuild ||
         state->needsFullStyleRecompute || !registry.view<const DirtyFlagsComponent>().empty();
}

bool ReserveReferenceBackupBudget(AnimationResourceBudget& budget, const std::string& value,
                                  const std::optional<RcString>& original,
                                  const AuthoredHrefEntry& source) {
  const std::size_t sourceNameBytes =
      source.name ? source.name->namespacePrefix.size() + source.name->name.size() : 0;
  return budget.reserveOutput(sizeof(AnimationReferenceBackup) + sizeof(PendingReferenceChange)) &&
         budget.reserveOutput(value.size()) &&
         budget.reserveOutput(original ? original->size() : 0) &&
         budget.reserveOutput(source.value ? source.value->size() : 0) &&
         budget.reserveOutput(sourceNameBytes);
}

bool ApplyReference(Registry& registry, Entity entity, ElementType type, const std::string& value) {
  auto& budget = registry.ctx().get<AnimationResourceBudget>();
  const bool image = IsImageReferenceType(type);
  const auto maximum =
      image ? AnimationResourceBudget::kMaximumSourceBytes : Reference::kMaximumHrefBytes;
  if (value.size() > maximum || value.find('\0') != std::string::npos) {
    return true;
  }
  const auto original = AnimationReferenceValue(registry, entity);
  const AuthoredHrefEntry source = AuthoredHref(registry, entity);
  if (!ReserveReferenceBackupBudget(budget, value, original, source)) {
    return false;
  }
  RcString applied(value);
  if (!image && !Reference(applied).hasSafeRepresentation()) {
    return true;
  }
  auto& backup = registry.emplace<AnimationReferenceBackup>(entity, type, original, source.name,
                                                            source.value, applied);
  if (type == ElementType::Use) {
    if (const auto* shadow = registry.try_get<ShadowTreeComponent>(entity)) {
      backup.originalUse = *shadow;
    }
  }
  SetReference(registry, entity, type, applied);
  return true;
}

/// Get the animated value of the reference of an element, or null if it is not animated.
const std::string* AnimatedReference(Registry& registry, Entity entity,
                                     const AnimatedValuesComponent& values) {
  auto it = values.overrides.find("href");
  if (it == values.overrides.end() && !RawHref(registry, entity)) {
    it = values.overrides.find("xlink:href");
  }
  return it != values.overrides.end() ? &it->second : nullptr;
}

}  // namespace

Entity PresentedUseContent(Registry& registry, Entity use) {
  const auto* values = registry.try_get<AnimatedValuesComponent>(use);
  const std::string* animated = values ? AnimatedReference(registry, use, *values) : nullptr;
  std::optional<ResolvedReference> content;
  if (animated && Reference(RcString(*animated)).hasSafeRepresentation()) {
    content = Reference(RcString(*animated)).resolve(registry);
  } else if (const auto* shadow = registry.try_get<ShadowTreeComponent>(use)) {
    content = shadow->mainTargetEntity(registry);
  }
  return content ? content->handle.entity() : Entity(entt::null);
}

std::optional<RcString> AuthoredReferenceValue(EntityHandle handle) {
  if (const auto* backup = handle.try_get<AnimationReferenceBackup>()) {
    return backup->original;
  }
  return AnimationReferenceValue(*handle.registry(), handle.entity());
}

void FinalizeAnimationReferences(Registry& registry, AnimationPass pass) {
  for (Entity entity : registry.view<PendingReferenceChange>()) {
    auto pending = std::move(registry.get<PendingReferenceChange>(entity));
    registry.remove<PendingReferenceChange>(entity);
    if (IsImageReferenceType(pending.type)) {
      ReplacePicture(registry, entity, pending,
                     /*isFromThisFrame=*/pass != AnimationPass::BeforeResources);
    }
    if (pending.isPictureReleased ||
        AnimationReferenceValue(registry, entity) != pending.previous) {
      InvalidateReference(registry, entity, pending.type);
    }
  }
}

void PreparePicturesForLoad(Registry& registry) {
  for (auto [entity, change] : registry.view<PendingReferenceChange>().each()) {
    if (IsImageReferenceType(change.type)) {
      ReplacePicture(registry, entity, change, /*isFromThisFrame=*/false);
    }
  }
}

bool ApplyAnimationReferencesForLoad(Registry& registry) {
  if (!WillRebuildComponents(registry) || (!AnimationSystem().mayAnimateReferences(registry) &&
                                           registry.view<AnimationReferenceBackup>().empty())) {
    return false;
  }
  RestoreAnimationReferences(registry);
  AnimationSystem().advanceReferences(registry,
                                      registry.ctx().get<SVGDocumentContext>().documentTime);
  if (!ApplyAnimationReferences(registry)) {
    RestoreAnimationReferences(registry);
  }
  PreparePicturesForLoad(registry);
  return true;
}

void RestoreAnimationReferences(Registry& registry, Entity target) {
  if (target != entt::null) {
    RestoreReference(registry, target);
  } else {
    for (Entity entity : registry.view<AnimationReferenceBackup>()) {
      RestoreReference(registry, entity);
    }
  }
}

bool ApplyAnimationReferences(Registry& registry) {
  for (auto [entity, values] : registry.view<AnimatedValuesComponent>().each()) {
    const auto type = ReferenceTargetType(registry, entity);
    if (!type) {
      continue;
    }
    const std::string* animated = AnimatedReference(registry, entity, values);
    if (animated && !ApplyReference(registry, entity, *type, *animated)) {
      return false;
    }
  }
  return true;
}

}  // namespace donner::svg::components
