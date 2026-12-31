#include "donner/svg/renderer/RenderSnapshot.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/VectorMap.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/components/text/TextCopyBytes.h"
#include "donner/svg/renderer/RenderSnapshotFilters.h"

#ifdef DONNER_TEXT_ENABLED
#include "donner/svg/renderer/PlacedTextGeometry.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/text/OpenTypeSvgGlyph.h"
#include "donner/svg/text/TextEngine.h"
#endif

namespace donner::svg {
#ifdef DONNER_TEXT_ENABLED
struct SnapshotFontPayload {
  std::vector<uint8_t> bytes;
  FontDataTrust trust = FontDataTrust::Untrusted;
  FontDataRenderingOptions rendering;
};
#endif
namespace {

struct BeginFrameCommand {
  RenderViewport viewport;
};

struct EndFrameCommand {};

struct SetTransformCommand {
  Transform2d transform;
};

struct PushTransformCommand {
  Transform2d transform;
};

struct PopTransformCommand {};

struct PushClipCommand {
  ResolvedClip clip;
};

struct PopClipCommand {};

struct PushIsolatedLayerCommand {
  double opacity = 1.0;
  MixBlendMode blendMode = MixBlendMode::Normal;
};

struct PopIsolatedLayerCommand {};

struct PushFilterLayerCommand {
  std::shared_ptr<const components::FilterGraph> filterGraph;  ///< Never null.
  std::optional<Box2d> filterRegion;
};

struct PopFilterLayerCommand {};

struct PushMaskCommand {
  std::optional<Box2d> maskBounds;
  MaskType maskType = MaskType::Luminance;
  ColorInterpolation colorInterpolation = ColorInterpolation::SRGB;
};

struct TransitionMaskToContentCommand {};

struct PopMaskCommand {};

struct PushMaskCompositeLayerCommand {
  MaskComposite mode = MaskComposite::Add;
};

struct PopMaskCompositeLayerCommand {};

/// Content that the driver could not draw.
struct RecordLostContentCommand {};

struct BeginPatternTileCommand {
  Box2d tileRect;
  Transform2d targetFromPattern;
  std::optional<Vector2i> rasterSize;  ///< Raster size of a window, or nullopt for a tile.

  /// Begin the tile or window on \p renderer.
  [[nodiscard]] bool begin(RendererInterface& renderer) const {
    return rasterSize ? renderer.beginPatternWindow(tileRect, targetFromPattern, *rasterSize)
                      : renderer.beginPatternTile(tileRect, targetFromPattern);
  }
};

struct EndPatternTileCommand {
  bool forStroke = false;
  std::optional<std::uint64_t> spanSlot;  ///< Text span pattern slot, or nullopt for the element.
};

struct SetPaintCommand {
  PaintParams paint;
};

/// Recorded `drawPath`. A snapshot outlives the document it was captured from, so unlike the
/// borrowed `PathShape` handed to the renderer this holds shared ownership of an immutable
/// snapshot-owned `Path`; repeated instances share the same payload and replay hands a
/// `PathShape` pointing back at that owned copy.
struct DrawPathCommand {
  std::shared_ptr<const Path> path;
  FillRule fillRule = FillRule::NonZero;
  StrokeParams stroke;
};

struct DrawRectCommand {
  Box2d rect;
  StrokeParams stroke;
};

struct DrawEllipseCommand {
  Box2d bounds;
  StrokeParams stroke;
};

struct DrawImageCommand {
  std::shared_ptr<const ImageResource> image;
  ImageParams params;
};

#ifdef DONNER_TEXT_ENABLED

using SnapshotFont = std::shared_ptr<const SnapshotFontPayload>;
#endif

/// Each source registry keeps its own font entity namespace and font-loading budget on replay.
struct SnapshotReplayFontState {
  struct Domain {
    Registry registry;
    std::shared_ptr<components::DocumentResourceFamilyBudget> decorationFamily;
#ifdef DONNER_TEXT_ENABLED
    VectorMap<const SnapshotFontPayload*, FontHandle> handles;
#endif
  };

  Domain& domain(size_t index) {
    if (index >= domains.size()) {
      domains.resize(index + 1);
    }
    if (!domains[index]) {
      domains[index] = std::make_unique<Domain>();
    }
    return *domains[index];
  }

  std::vector<std::unique_ptr<Domain>> domains;
#ifdef DONNER_TEXT_ENABLED
  /// Replayed SVG glyph selection of each recorded text root.
  std::unordered_map<size_t, std::shared_ptr<OpenTypeSvgGlyphSelector>> svgGlyphRoots;
#endif
};

struct DrawTextCommand {
  components::ComputedTextComponent text;
  TextParams params;
  std::vector<css::FontFace> fontFaces;
  std::vector<std::uint8_t> spanDrawMask;
  std::optional<size_t> fontDomain;
#ifdef DONNER_TEXT_ENABLED
  std::vector<SnapshotFont> preparedFonts;
  /// Fallback faces of prepared glyphs, keyed by the glyph's ordinal across all prepared runs.
  std::vector<std::pair<size_t, SnapshotFont>> preparedGlyphFonts;
  /// Text root whose SVG glyph selection this group draw shares, numbered in recording order.
  std::optional<size_t> svgGlyphRoot;
  /// That root's selection order, on the first recorded draw of the root only.
  std::vector<std::pair<SnapshotFont, int>> svgGlyphOrder;
#endif
};

using RenderCommand =
    std::variant<BeginFrameCommand, EndFrameCommand, SetTransformCommand, PushTransformCommand,
                 PopTransformCommand, PushClipCommand, PopClipCommand, PushIsolatedLayerCommand,
                 PopIsolatedLayerCommand, PushFilterLayerCommand, PopFilterLayerCommand,
                 PushMaskCommand, TransitionMaskToContentCommand, PopMaskCommand,
                 PushMaskCompositeLayerCommand, PopMaskCompositeLayerCommand,
                 RecordLostContentCommand, BeginPatternTileCommand, EndPatternTileCommand,
                 SetPaintCommand, DrawPathCommand, DrawRectCommand, DrawEllipseCommand,
                 DrawImageCommand, DrawTextCommand>;

template <typename... Ts>
struct Overloaded : Ts... {
  using Ts::operator()...;
};

template <typename... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

struct SourceEntityKey {
  Registry* registry = nullptr;
  Entity entity = entt::null;

  bool operator==(const SourceEntityKey& other) const = default;
};

/// Identifies the font-loading domain of a source. The weak ownership stops a destroyed source from
/// matching a new one at the same address. The pointer is used only for a source without an
/// installed domain.
struct FontDomainKey {
  std::weak_ptr<const void> owner;
  Registry* uninitializedSource = nullptr;
  size_t retainedIdentityBytes = 0;

  bool operator==(const FontDomainKey& other) const {
    return !owner.owner_before(other.owner) && !other.owner.owner_before(owner) &&
           uninitializedSource == other.uninitializedSource;
  }
};

FontDomainKey GetFontDomainKey(Registry& source) {
#ifdef DONNER_TEXT_ENABLED
  if (const auto* manager = source.ctx().find<FontManager>()) {
    auto identity = manager->fontDomainIdentity();
    auto& owner = identity.owner;
    const std::weak_ptr<const void> empty;
    if (owner.owner_before(empty) || empty.owner_before(owner)) {
      return {std::move(owner), nullptr, identity.retainedStorageBytes};
    }
  }
#endif
  return {{}, &source};
}

struct FontSourceKey {
  FontDomainKey domain;
  Entity entity = entt::null;

  bool operator==(const FontSourceKey& other) const = default;
};

/// Conservative size of a map node or control block with its value. The limit counts weak keys as
/// well as encoded bytes, also for domains whose faces are refused.
template <typename Value>
constexpr size_t SnapshotNodeBytes = sizeof(Value) + 4 * sizeof(void*);

/// True if \p span has the font list of a pseudo-element. Such a list can be a part of the style of
/// the pseudo-element, and then keeps all of that style, or count against the same limit.
bool HasPseudoElementFontList(const components::ComputedTextComponent::TextSpan& span) {
  return span.fontFamilies && (span.hasFirstLinePseudoStyle || span.hasFirstLetterPseudoStyle);
}

/// Gives \p spans and \p firstLineRootBox, which can be null, their own copies of the font lists of
/// pseudo-elements. Neighboring spans that share a list share the copy, and so do the box and the
/// first span with such a list.
void CopyPseudoElementFontLists(std::span<components::ComputedTextComponent::TextSpan> spans,
                                components::ComputedTextComponent::TextSpan* firstLineRootBox) {
  std::shared_ptr<const SmallVector<RcString, 1>> source;
  std::shared_ptr<const SmallVector<RcString, 1>> copy;
  const auto copyList = [&](components::ComputedTextComponent::TextSpan& span) {
    if (!HasPseudoElementFontList(span)) {
      return;
    }
    if (span.fontFamilies != source) {
      source = span.fontFamilies;
      copy = std::make_shared<const SmallVector<RcString, 1>>(*source);
    }
    span.fontFamilies = copy;
  };
  if (firstLineRootBox != nullptr) {
    copyList(*firstLineRootBox);
  }
  for (components::ComputedTextComponent::TextSpan& span : spans) {
    copyList(span);
  }
}

class SnapshotResourceMapper {
public:
  explicit SnapshotResourceMapper(Registry& registry) : registry_(registry) {}

  void setMaximumCapturedFontBytes(size_t maximum) { maximumCapturedFontBytes_ = maximum; }
  void setMaximumCapturedDecorationBytes(std::size_t maximum) {
    maximumCapturedDecorationBytes_ = maximum;
    if (capturedDecorationBytes_ == 0) {
      components::DocumentResourceFamilyBudget::Limits limits;
      limits.geometryBytes = maximum;
      limits.maximumTotalRetainedBytes = maximum;
      decorationFamily_ = std::make_shared<components::DocumentResourceFamilyBudget>(limits);
    }
  }
  bool fontPayloadLimitExceeded() const { return fontPayloadLimitExceeded_; }
  bool decorationPayloadLimitExceeded() const { return decorationPayloadLimitExceeded_; }

  components::ResolvedPaintServer mapPaint(components::ResolvedPaintServer paint) {
    if (auto* ref = std::get_if<components::PaintResolvedReference>(&paint)) {
      *ref = mapPaintReference(*ref);
    }
    return paint;
  }

  PaintParams mapPaintParams(PaintParams paint) {
    paint.fill = mapPaint(std::move(paint.fill));
    paint.stroke = mapPaint(std::move(paint.stroke));
    paint.spanContextFill = mapPaint(std::move(paint.spanContextFill));
    paint.spanContextStroke = mapPaint(std::move(paint.spanContextStroke));
    return paint;
  }

  void clearSpanEmphasisFontState(components::ComputedTextComponent::TextSpan& span) {
#ifdef DONNER_TEXT_ENABLED
    if (span.emphasis) {
      // INVARIANT: Drop live registry handles and stale payloads; drawText() captures the
      // winning fallback face for the current font domain when prepared runs exist.
      span.emphasis->customMarkFont = FontHandle();
      span.emphasis->snapshotCustomMarkFont.reset();
    }
#else
    (void)span;
#endif
  }

  /// Decoration faces are copied only when the draw's font domain was admitted; a refused
  /// domain replays in isolation and must not retain or borrow any face.
  components::ComputedTextComponent mapComputedText(Registry& sourceRegistry,
                                                    components::ComputedTextComponent text,
                                                    bool captureFonts) {
    std::shared_ptr<components::ComputedTextComponent::TextSpan> firstLineRootBox;
    if (text.firstLineRootBox) {
      firstLineRootBox =
          std::make_shared<components::ComputedTextComponent::TextSpan>(*text.firstLineRootBox);
      firstLineRootBox->sourceEntity = entt::null;
      firstLineRootBox->pseudoStyle.reset();
    }
    CopyPseudoElementFontLists(text.spans, firstLineRootBox.get());
    text.firstLineRootBox = std::move(firstLineRootBox);
    for (auto& span : text.spans) {
      span.sourceEntity = entt::null;
      span.textPathSourceEntity = entt::null;
      // INVARIANT: Drop the styles of pseudo-elements. The span has the values that a replay needs
      // from them, and they count against the style limit of the document while they exist.
      span.pseudoStyle.reset();
      span.firstLineDecorationStyle = {};
      span.firstLetterDecorationStyle = {};
      span.resolvedFill = mapPaint(std::move(span.resolvedFill));
      span.resolvedStroke = mapPaint(std::move(span.resolvedStroke));
      clearSpanEmphasisFontState(span);
      if (span.decorations) {
        const auto previous = span.decorations;
        std::array<components::TextDecorationOrigin,
                   components::TextDecorationData::kMaximumOrigins>
            origins;
        std::copy(previous->origins().begin(), previous->origins().end(), origins.begin());
        for (std::size_t index = 0; index < previous->origins().size(); ++index) {
          auto& origin = origins[index];
          origin.fill = mapPaint(std::move(origin.fill));
          origin.stroke = mapPaint(std::move(origin.stroke));
#ifdef DONNER_TEXT_ENABLED
          if (origin.font) {
            origin.snapshotFont =
                captureFonts ? captureFont(sourceRegistry, origin.font->font) : SnapshotFont();
            origin.font->font = FontHandle();
          }
#else
          (void)sourceRegistry;
          (void)captureFonts;
#endif
        }
        const std::size_t bytes =
            sizeof(components::TextDecorationData) +
            previous->origins().size() * sizeof(components::TextDecorationOrigin);
        if (capturedDecorationBytes_ > maximumCapturedDecorationBytes_ ||
            bytes > maximumCapturedDecorationBytes_ - capturedDecorationBytes_) {
          span.decorations.reset();
        } else {
          span.decorations = components::TextDecorationData::Create(
              decorationFamily_, std::span(origins).first(previous->origins().size()));
          if (span.decorations) {
            capturedDecorationBytes_ += bytes;
          }
        }
        if (!span.decorations) {
          decorationPayloadLimitExceeded_ = true;
          span.textDecoration = TextDecoration::None;
        }
      }
    }
    return text;
  }

  std::optional<size_t> captureTextDomain(Registry& sourceRegistry) {
    const FontDomainKey key = GetFontDomainKey(sourceRegistry);
    if (const auto* it = textDomains_.find(key); it != textDomains_.end()) {
      return it->second;
    }
    const size_t cost =
        SnapshotNodeBytes<std::pair<const FontDomainKey, size_t>> + key.retainedIdentityBytes;
    if (!admitFontStorage(cost)) {
      return std::nullopt;
    }
    const size_t domain = textDomains_.size();
    textDomains_.tryEmplace(key, domain);
    return domain;
  }

  bool admitFontStorage(size_t bytes) {
    if (fontPayloadLimitExceeded_ || capturedFontBytes_ > maximumCapturedFontBytes_ ||
        bytes > maximumCapturedFontBytes_ - capturedFontBytes_) {
      fontPayloadLimitExceeded_ = true;
      return false;
    }
    capturedFontBytes_ += bytes;
    return true;
  }

#ifdef DONNER_TEXT_ENABLED
  SnapshotFont captureFont(Registry& sourceRegistry, FontHandle handle) {
    if (!handle) {
      return {};
    }
    // INVARIANT: Key by document and entity. Two sub-documents can use the same entity id, and one
    // would replay with the font of the other.
    const FontSourceKey key{GetFontDomainKey(sourceRegistry), handle.entity()};
    if (const auto* it = capturedFonts_.find(key); it != capturedFonts_.end()) {
      return it->second;
    }
    const auto* manager = sourceRegistry.ctx().find<FontManager>();
    if (manager == nullptr) {
      return {};
    }
    const std::span<const uint8_t> bytes = manager->fontData(handle);
    if (bytes.empty()) {
      return {};
    }
    constexpr size_t metadata = SnapshotNodeBytes<SnapshotFontPayload> +
                                SnapshotNodeBytes<std::pair<const FontSourceKey, SnapshotFont>>;
    if (bytes.size() > maximumCapturedFontBytes_ ||
        metadata > maximumCapturedFontBytes_ - bytes.size() ||
        !admitFontStorage(bytes.size() + metadata)) {
      fontPayloadLimitExceeded_ = true;
      return {};
    }
    auto payload = std::make_shared<SnapshotFontPayload>();
    payload->bytes.assign(bytes.begin(), bytes.end());
    payload->trust =
        manager->isTrustedFont(handle) ? FontDataTrust::Trusted : FontDataTrust::Untrusted;
    payload->rendering = FontDataRenderingOptions{manager->providerFaceRequest(handle),
                                                  manager->isGenericSansProviderFont(handle),
                                                  manager->isImmutableCatalogFont(handle)};
    capturedFonts_.tryEmplace(key, payload);
    return payload;
  }
#endif

  ResolvedClip mapClip(ResolvedClip clip) {
    // INVARIANT: A replayed clip carries no handle into the live registry, or a backend keeps state
    // on an entity that can be gone.
    clip.sourceEntity = EntityHandle();
    if (clip.mask.has_value()) {
      clip.mask = mapMask(*clip.mask);
    }
    return clip;
  }

private:
  template <typename Component>
  void cloneIfPresent(EntityHandle source, Entity target) {
    if (const auto* component = source.try_get<Component>()) {
      registry_.emplace<Component>(target, *component);
    }
  }

  EntityHandle mapHandle(EntityHandle source) {
    if (!source.valid()) {
      return EntityHandle();
    }

    const SourceEntityKey key{source.registry(), source.entity()};
    if (const auto* it = mappedEntities_.find(key); it != mappedEntities_.end()) {
      return EntityHandle(registry_, it->second);
    }

    const Entity target = registry_.create();
    mappedEntities_.tryEmplace(key, target);

    cloneIfPresent<components::ComputedGradientComponent>(source, target);
    cloneIfPresent<components::ComputedLinearGradientComponent>(source, target);
    cloneIfPresent<components::ComputedRadialGradientComponent>(source, target);
    cloneIfPresent<components::ComputedLocalTransformComponent>(source, target);
    cloneIfPresent<components::ComputedPatternComponent>(source, target);
    if (const auto mask = components::PresentedMaskComponent(*source.registry(), source.entity())) {
      registry_.emplace_or_replace<components::MaskComponent>(target, *mask);
    }
    renderer_detail::CopyComputedFilter(source, EntityHandle(registry_, target));

    return EntityHandle(registry_, target);
  }

  ResolvedReference mapReference(ResolvedReference reference) {
    reference.handle = mapHandle(reference.handle);
    return reference;
  }

  components::PaintResolvedReference mapPaintReference(
      components::PaintResolvedReference reference) {
    reference.reference = mapReference(reference.reference);
    reference.subtreeInfo.reset();
    return reference;
  }

  components::ResolvedMask mapMask(components::ResolvedMask mask) {
    mask.reference = mapReference(mask.reference);
    mask.subtreeInfo.reset();
    const auto layers = mask.layers();
    const bool needsLayerRemap =
        std::any_of(layers.begin(), layers.end(), [](const components::ResolvedMaskLayer& layer) {
          return layer.reference.valid() || layer.subtreeInfo.has_value();
        });
    if (needsLayerRemap) {
      std::vector<components::ResolvedMaskLayer> mapped(layers.begin(), layers.end());
      for (auto& layer : mapped) {
        layer.reference = mapReference(layer.reference);
        layer.subtreeInfo.reset();
      }
      mask.sharedLayers =
          std::make_shared<const std::vector<components::ResolvedMaskLayer>>(std::move(mapped));
    }
    return mask;
  }

  std::shared_ptr<components::DocumentResourceFamilyBudget> decorationFamily_ =
      std::make_shared<components::DocumentResourceFamilyBudget>();
  std::size_t maximumCapturedDecorationBytes_ = RenderSnapshot::kMaximumCapturedDecorationBytes;
  std::size_t capturedDecorationBytes_ = 0;
  Registry& registry_;
  VectorMap<SourceEntityKey, Entity> mappedEntities_;
  VectorMap<FontDomainKey, size_t> textDomains_;
  size_t maximumCapturedFontBytes_ = RenderSnapshot::kMaximumCapturedFontBytes;
  size_t capturedFontBytes_ = 0;
  bool fontPayloadLimitExceeded_ = false;
  bool decorationPayloadLimitExceeded_ = false;
#ifdef DONNER_TEXT_ENABLED
  VectorMap<FontSourceKey, SnapshotFont> capturedFonts_;
#endif
};

std::size_t CountReferenceToRegistry(const EntityHandle& handle, const Registry& registry) {
  return handle.registry() == &registry ? 1u : 0u;
}

std::size_t CountReferenceToRegistry(const ResolvedReference& reference, const Registry& registry) {
  return CountReferenceToRegistry(reference.handle, registry);
}

std::size_t CountReferenceToRegistry(const components::ResolvedPaintServer& paint,
                                     const Registry& registry) {
  if (const auto* ref = std::get_if<components::PaintResolvedReference>(&paint)) {
    return CountReferenceToRegistry(ref->reference, registry);
  }
  return 0;
}

std::size_t CountReferenceToRegistry(const PaintParams& paint, const Registry& registry) {
  return CountReferenceToRegistry(paint.fill, registry) +
         CountReferenceToRegistry(paint.stroke, registry) +
         CountReferenceToRegistry(paint.spanContextFill, registry) +
         CountReferenceToRegistry(paint.spanContextStroke, registry);
}

std::size_t CountReferenceToRegistry(const components::ResolvedMask& mask,
                                     const Registry& registry) {
  std::size_t count = CountReferenceToRegistry(mask.reference, registry);
  for (const auto& layer : mask.layers()) {
    count += CountReferenceToRegistry(layer.reference, registry);
  }
  return count;
}

/// Counts the source entity and the mask of \p clip. Its clip path shapes hold no handles.
std::size_t CountReferenceToRegistry(const ResolvedClip& clip, const Registry& registry) {
  std::size_t count = CountReferenceToRegistry(clip.sourceEntity, registry);
  if (clip.mask.has_value()) {
    count += CountReferenceToRegistry(*clip.mask, registry);
  }
  return count;
}

std::size_t CountReferenceToRegistry(const components::ComputedTextComponent& text,
                                     const Registry& registry) {
  std::size_t count = 0;
  for (const auto& span : text.spans) {
    count += CountReferenceToRegistry(span.resolvedFill, registry);
    count += CountReferenceToRegistry(span.resolvedStroke, registry);
    if (span.decorations) {
      for (const auto& origin : span.decorations->origins()) {
        count += CountReferenceToRegistry(origin.fill, registry);
        count += CountReferenceToRegistry(origin.stroke, registry);
      }
    }
  }
  return count;
}

std::size_t CountReferenceToRegistry(const RenderCommand& command, const Registry& registry) {
  return std::visit(Overloaded{
                        [&](const PushClipCommand& value) {
                          return CountReferenceToRegistry(value.clip, registry);
                        },
                        [&](const SetPaintCommand& value) {
                          return CountReferenceToRegistry(value.paint, registry);
                        },
                        [&](const DrawImageCommand& value) {
                          return CountReferenceToRegistry(value.params.sourceEntity, registry);
                        },
                        [&](const DrawTextCommand& value) {
                          return CountReferenceToRegistry(value.text, registry);
                        },
                        [](const auto&) -> std::size_t { return 0; },
                    },
                    command);
}

#ifdef DONNER_TEXT_ENABLED
FontHandle LoadSnapshotFont(FontManager& manager, const SnapshotFont& font,
                            SnapshotReplayFontState::Domain& domain) {
  if (!font) {
    return FontHandle();
  }
  const SnapshotFontPayload* key = font.get();
  if (const auto* it = domain.handles.find(key); it != domain.handles.end()) {
    return it->second;
  }
  const FontHandle loaded =
      manager.loadFontData(std::span<const uint8_t>(font->bytes.data(), font->bytes.size()),
                           font->trust, font->rendering);
  domain.handles.tryEmplace(key, loaded);
  return loaded;
}

/// Replaces recorded prepared-run and fallback-glyph fonts with faces loaded into \p manager.
void LoadPreparedTextFonts(PreparedTextDraw& prepared, const DrawTextCommand& command,
                           FontManager& manager, SnapshotReplayFontState::Domain& domain) {
  auto glyphFont = command.preparedGlyphFonts.begin();
  size_t glyphOrdinal = 0;
  for (size_t i = 0; i < prepared.runs.size(); ++i) {
    prepared.runs[i].font = i < command.preparedFonts.size()
                                ? LoadSnapshotFont(manager, command.preparedFonts[i], domain)
                                : FontHandle();
    for (TextGlyph& glyph : prepared.runs[i].glyphs) {
      if (glyphFont != command.preparedGlyphFonts.end() && glyphFont->first == glyphOrdinal) {
        glyph.font = LoadSnapshotFont(manager, glyphFont->second, domain);
        if (!glyph.font) {
          // INVARIANT: Clear the glyph id with the face, or it selects an unrelated glyph of the
          // face of the run.
          glyph.glyphIndex = 0;
        }
        ++glyphFont;
      }
      ++glyphOrdinal;
    }
  }
}

/// The replayed selection of the text root that \p command draws a group of. The first draw of a
/// root repeats the recorded selection order with the replay faces, so every group of the root
/// sees the decisions recording made, under one set of per-root caps.
std::shared_ptr<OpenTypeSvgGlyphSelector> ReplaySvgGlyphRoot(
    const DrawTextCommand& command, Registry& registry, FontManager& manager,
    SnapshotReplayFontState::Domain& domain, SnapshotReplayFontState& replayFonts) {
  auto& selector = replayFonts.svgGlyphRoots[*command.svgGlyphRoot];
  if (!selector) {
    selector = std::make_shared<OpenTypeSvgGlyphSelector>();
    for (const auto& [font, glyphIndex] : command.svgGlyphOrder) {
      (void)selector->select(registry, manager, LoadSnapshotFont(manager, font, domain),
                             glyphIndex);
    }
  }
  return selector;
}

/// Rebuilds each span's decoration origins with faces loaded into \p manager, owned by the
/// replay domain's decoration budget.
void LoadDecorationFonts(components::ComputedTextComponent& text, FontManager& manager,
                         SnapshotReplayFontState::Domain& domain) {
  for (auto& span : text.spans) {
    if (!span.decorations) {
      continue;
    }
    const auto previous = span.decorations;
    std::array<components::TextDecorationOrigin, components::TextDecorationData::kMaximumOrigins>
        origins;
    std::copy(previous->origins().begin(), previous->origins().end(), origins.begin());
    for (std::size_t index = 0; index < previous->origins().size(); ++index) {
      auto& origin = origins[index];
      if (origin.font) {
        origin.font->font = LoadSnapshotFont(manager, origin.snapshotFont, domain);
      }
    }
    if (!domain.decorationFamily) {
      domain.decorationFamily =
          std::make_shared<components::DocumentResourceFamilyBudget>(previous->family()->limits());
    }
    span.decorations = components::TextDecorationData::Create(
        domain.decorationFamily, std::span(origins).first(previous->origins().size()));
    if (!span.decorations) {
      span.textDecoration = TextDecoration::None;
    }
  }
}

/// Loads replay-captured fallback faces for custom `text-emphasis` string marks.
void LoadEmphasisFonts(components::ComputedTextComponent& text, FontManager& manager,
                       SnapshotReplayFontState::Domain& domain) {
  for (auto& span : text.spans) {
    if (span.emphasis && span.emphasis->snapshotCustomMarkFont) {
      span.emphasis->customMarkFont =
          LoadSnapshotFont(manager, span.emphasis->snapshotCustomMarkFont, domain);
    }
  }
}

/// Resolves the emphasis-mark pixel height for \p run using `params.fontSize` as a unit-aware
/// fallback when `usedFontSizePx` is unset.
float ResolveEmphasisMarkSize(const TextRun& run, const TextParams& params) {
  const double runSizePx = run.usedFontSizePx > 0.0f
                               ? static_cast<double>(run.usedFontSizePx)
                               : params.fontSize.toPixels(params.viewBox, params.fontMetrics);
  return static_cast<float>(runSizePx * 0.5);
}

/// Returns the run's variation settings, falling back to the span's when the run carries none.
const FontVariationSettings* ResolveEmphasisVariations(
    const TextRun& run, const components::ComputedTextComponent::TextSpan& span) {
  if (!run.fontVariationSettings.empty()) {
    return &run.fontVariationSettings;
  }
  return span.fontVariationSettings.empty() ? nullptr : &span.fontVariationSettings;
}

bool AllowsSyntheticOblique(const components::ComputedTextComponent::TextSpan& span) {
  return span.fontSynthesisStyle == FontSynthesisStyle::Auto ||
         (span.fontSynthesisStyle == FontSynthesisStyle::ObliqueOnly &&
          span.fontStyle.style == FontStyle::Oblique);
}

/// Resolves and captures the winning fallback face for one span's custom `text-emphasis` mark.
void CaptureSpanCustomEmphasisFont(const TextEngine& textEngine, const TextRun& run,
                                   const TextParams& params,
                                   components::ComputedTextComponent::TextSpan& span,
                                   std::size_t& emphasisWorkRemaining,
                                   const std::function<SnapshotFont(FontHandle)>& captureFont) {
  if (!span.emphasis || span.emphasis->style.kind != TextEmphasisStyle::Kind::String || !run.font ||
      emphasisWorkRemaining == 0) {
    return;
  }
  const std::string_view firstGrapheme = FirstEmphasisGraphemeSlice(span.emphasis->style.text);
  const float markSize = ResolveEmphasisMarkSize(run, params);
  if (firstGrapheme.empty() || !(markSize > 0.0f) || !std::isfinite(markSize)) {
    return;
  }
  const std::span<const RcString> elementFamilies(params.fontFamilies.data(),
                                                  params.fontFamilies.size());
  const std::span<const RcString> families =
      span.fontFamilyList().empty() ? elementFamilies : span.fontFamilyList();
  const TextEngine::ShapedTextOutlineBudget outlineBudget{
      .remainingWork = &emphasisWorkRemaining,
  };
  const TextEngine::ShapedTextOutlineResult selected =
      textEngine.shapedTextOutlineResultWithFallback(
          run.font, markSize, firstGrapheme, families, span.fontWeight,
          static_cast<int>(span.fontStyle.faceStyle()), static_cast<int>(span.fontStretch),
          outlineBudget, ResolveEmphasisVariations(run, span), AllowsSyntheticOblique(span),
          span.fontVariant, span.fontSynthesisSmallCaps);
  if (selected.font) {
    span.emphasis->snapshotCustomMarkFont = captureFont(selected.font);
  }
}

/// Resolves and captures the winning fallback face for each custom `text-emphasis` string mark.
void CaptureCustomEmphasisFonts(Registry& sourceRegistry, bool hasFontDomain,
                                const PreparedTextDraw& prepared, const TextParams& params,
                                std::span<components::ComputedTextComponent::TextSpan> spans,
                                const std::function<SnapshotFont(FontHandle)>& captureFont) {
  const TextEngine* textEngine = hasFontDomain ? sourceRegistry.ctx().find<TextEngine>() : nullptr;
  if (textEngine == nullptr) {
    return;
  }
  std::size_t emphasisWorkRemaining = Path::kMaximumGeometryQueryWork;
  for (size_t i = 0; i < spans.size() && i < prepared.runs.size(); ++i) {
    CaptureSpanCustomEmphasisFont(*textEngine, prepared.runs[i], params, spans[i],
                                  emphasisWorkRemaining, captureFont);
  }
}
#endif

void ReplayCommand(const RenderCommand& command, RendererInterface& renderer,
                   SnapshotReplayFontState& replayFonts) {
  std::visit(
      Overloaded{
          [&](const BeginFrameCommand& value) { renderer.beginFrame(value.viewport); },
          [&](const EndFrameCommand&) { renderer.endFrame(); },
          [&](const SetTransformCommand& value) { renderer.setTransform(value.transform); },
          [&](const PushTransformCommand& value) { renderer.pushTransform(value.transform); },
          [&](const PopTransformCommand&) { renderer.popTransform(); },
          [&](const PushClipCommand& value) { renderer.pushClip(value.clip); },
          [&](const PopClipCommand&) { renderer.popClip(); },
          [&](const PushIsolatedLayerCommand& value) {
            renderer.pushIsolatedLayer(value.opacity, value.blendMode);
          },
          [&](const PopIsolatedLayerCommand&) { renderer.popIsolatedLayer(); },
          [&](const PushFilterLayerCommand& value) {
            renderer.pushFilterLayer(*value.filterGraph, value.filterRegion);
          },
          [&](const PopFilterLayerCommand&) { renderer.popFilterLayer(); },
          [&](const PushMaskCommand& value) {
            if (value.colorInterpolation == ColorInterpolation::LinearRGB) {
              renderer.pushMask(value.maskBounds, value.maskType, value.colorInterpolation);
            } else {
              renderer.pushMask(value.maskBounds, value.maskType);
            }
          },
          [&](const TransitionMaskToContentCommand&) { renderer.transitionMaskToContent(); },
          [&](const PopMaskCommand&) { renderer.popMask(); },
          [&](const PushMaskCompositeLayerCommand& value) {
            renderer.pushMaskCompositeLayer(value.mode);
          },
          [&](const PopMaskCompositeLayerCommand&) { renderer.popMaskCompositeLayer(); },
          [&](const RecordLostContentCommand&) { renderer.recordLostContent(); },
          [&](const BeginPatternTileCommand& value) { (void)value.begin(renderer); },
          [&](const EndPatternTileCommand& value) {
            renderer.endPatternTile(value.forStroke, value.spanSlot);
          },
          [&](const SetPaintCommand& value) { renderer.setPaint(value.paint); },
          [&](const DrawPathCommand& value) {
            renderer.drawPath(PathShape{value.path.get(), value.fillRule}, value.stroke);
          },
          [&](const DrawRectCommand& value) { renderer.drawRect(value.rect, value.stroke); },
          [&](const DrawEllipseCommand& value) {
            renderer.drawEllipse(value.bounds, value.stroke);
          },
          [&](const DrawImageCommand& value) {
            if (value.image != nullptr) {
              renderer.drawImage(*value.image, value.params);
            }
          },
          [&](const DrawTextCommand& value) {
            // INVARIANT: A draw without a captured domain gets an empty registry of its own, or it
            // could use the faces of another document.
            auto refusedDomain =
                value.fontDomain ? nullptr : std::make_unique<SnapshotReplayFontState::Domain>();
            auto& domain =
                value.fontDomain ? replayFonts.domain(*value.fontDomain) : *refusedDomain;
            Registry& textRegistry = domain.registry;
#ifdef DONNER_TEXT_ENABLED
            auto& fontManager = textRegistry.ctx().contains<FontManager>()
                                    ? textRegistry.ctx().get<FontManager>()
                                    : textRegistry.ctx().emplace<FontManager>(textRegistry);
            auto& textEngine =
                textRegistry.ctx().contains<TextEngine>()
                    ? textRegistry.ctx().get<TextEngine>()
                    : textRegistry.ctx().emplace<TextEngine>(fontManager, textRegistry);
            textEngine.addFontFaces(value.fontFaces);
#endif

            TextParams params = value.params;
            params.fontFaces =
                std::span<const css::FontFace>(value.fontFaces.data(), value.fontFaces.size());
            params.spanDrawMask = value.spanDrawMask;
            params.textRootEntity = entt::null;
#ifdef DONNER_TEXT_ENABLED
            if (params.preparedTextDraw) {
              auto prepared = std::make_shared<PreparedTextDraw>(*params.preparedTextDraw);
              LoadPreparedTextFonts(*prepared, value, fontManager, domain);
              params.preparedTextDraw = std::move(prepared);
            }
            if (value.svgGlyphRoot && value.fontDomain) {
              params.svgGlyphSelector =
                  ReplaySvgGlyphRoot(value, textRegistry, fontManager, domain, replayFonts);
            }
            components::ComputedTextComponent text = value.text;
            LoadDecorationFonts(text, fontManager, domain);
            LoadEmphasisFonts(text, fontManager, domain);
            renderer.drawText(textRegistry, text, params);
#else
            renderer.drawText(textRegistry, value.text, params);
#endif
          },
      },
      command);
}

}  // namespace

struct RenderSnapshot::Impl {
  std::uint64_t sourceRevision = 0;
  Registry resourceRegistry;
  SnapshotResourceMapper resourceMapper{resourceRegistry};
  std::vector<RenderCommand> commands;
  std::size_t maximumCommandCount = RenderSnapshot::kMaximumCommandCount;
  bool commandLimitExceeded = false;
  std::size_t maximumCapturedImageBytes = RenderSnapshot::kMaximumCapturedImageBytes;
  std::size_t capturedImageBytes = 0;
  bool imagePayloadLimitExceeded = false;
  std::size_t maximumCapturedTextBytes = RenderSnapshot::kMaximumCapturedTextBytes;
  std::size_t capturedTextBytes = 0;
  bool textPayloadLimitExceeded = false;
  std::size_t maximumCapturedFilterBytes = RenderSnapshot::kMaximumCapturedFilterBytes;
  std::size_t capturedFilterBytes = 0;
  bool filterPayloadLimitExceeded = false;
#ifdef DONNER_TEXT_ENABLED
  /// Number of each text root whose shared SVG glyph selection was recorded. The recorded
  /// selections are kept for the snapshot's life, so that no other root's selection can reuse an
  /// address in the map.
  std::unordered_map<const OpenTypeSvgGlyphSelector*, size_t> svgGlyphRoots;
  std::vector<std::shared_ptr<const OpenTypeSvgGlyphSelector>> recordedSvgGlyphRoots;
#endif
};

RenderSnapshot::RenderSnapshot() : impl_(std::make_unique<Impl>()) {}

RenderSnapshot::~RenderSnapshot() = default;

RenderSnapshot::RenderSnapshot(RenderSnapshot&& other) noexcept = default;

RenderSnapshot& RenderSnapshot::operator=(RenderSnapshot&& other) noexcept = default;

std::uint64_t RenderSnapshot::sourceRevision() const {
  return impl_->sourceRevision;
}

std::size_t RenderSnapshot::commandCount() const {
  return impl_->commands.size();
}

std::size_t RenderSnapshot::estimatedCommandStorageBytes() const {
  return sizeof(Impl) + impl_->commands.capacity() * sizeof(RenderCommand);
}

std::size_t RenderSnapshot::liveRegistryReferenceCountForTesting(const Registry& registry) const {
  std::size_t count = 0;
  for (const RenderCommand& command : impl_->commands) {
    count += CountReferenceToRegistry(command, registry);
  }
  return count;
}

bool RenderSnapshot::fontPayloadLimitExceeded() const {
  return impl_->resourceMapper.fontPayloadLimitExceeded();
}

bool RenderSnapshot::decorationPayloadLimitExceeded() const {
  return impl_->resourceMapper.decorationPayloadLimitExceeded();
}

bool RenderSnapshot::commandLimitExceeded() const {
  return impl_->commandLimitExceeded;
}

bool RenderSnapshot::imagePayloadLimitExceeded() const {
  return impl_->imagePayloadLimitExceeded;
}

std::size_t RenderSnapshot::capturedImagePayloadBytesForTesting() const {
  return impl_->capturedImageBytes;
}

bool RenderSnapshot::textPayloadLimitExceeded() const {
  return impl_->textPayloadLimitExceeded;
}

std::size_t RenderSnapshot::capturedTextPayloadBytesForTesting() const {
  return impl_->capturedTextBytes;
}

bool RenderSnapshot::filterPayloadLimitExceeded() const {
  return impl_->filterPayloadLimitExceeded;
}

std::size_t RenderSnapshot::capturedFilterPayloadBytesForTesting() const {
  return impl_->capturedFilterBytes;
}

void RenderSnapshot::replay(RendererInterface& renderer) const {
  if (impl_->commandLimitExceeded) {
    return;
  }
  SnapshotReplayFontState replayFonts;
  std::size_t rejectedPatternDepth = 0;
  for (const RenderCommand& command : impl_->commands) {
    if (const auto* beginPattern = std::get_if<BeginPatternTileCommand>(&command)) {
      if (rejectedPatternDepth > 0 || !beginPattern->begin(renderer)) {
        ++rejectedPatternDepth;
      }
      continue;
    }

    if (const auto* endPattern = std::get_if<EndPatternTileCommand>(&command)) {
      if (rejectedPatternDepth > 0) {
        --rejectedPatternDepth;
      } else {
        renderer.endPatternTile(endPattern->forStroke, endPattern->spanSlot);
      }
      continue;
    }

    if (rejectedPatternDepth > 0) {
      continue;
    }
    ReplayCommand(command, renderer, replayFonts);
  }
}

void RenderSnapshot::setSourceRevision(std::uint64_t revision) {
  impl_->sourceRevision = revision;
}

struct RenderSnapshotRecorder::PathDeduplicator {
  struct EntityPathKey {
    const Registry* registry = nullptr;
    Entity entity = entt::null;
    const Path* sourcePath = nullptr;

    bool operator==(const EntityPathKey& other) const = default;
  };

  struct EntityPathKeyHash {
    std::size_t operator()(const EntityPathKey& key) const noexcept {
      std::uint64_t hash = 14695981039346656037ULL;
      const auto mix = [&](std::uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ULL;
      };
      mix(reinterpret_cast<std::uintptr_t>(key.registry));
      mix(static_cast<std::uint64_t>(entt::to_integral(key.entity)));
      mix(reinterpret_cast<std::uintptr_t>(key.sourcePath));
      return static_cast<std::size_t>(hash ^ (hash >> 32));
    }
  };

  static bool PathsBitwiseEqual(const Path& lhs, const Path& rhs) {
    const std::span<const Path::Command> lhsCommands = lhs.commands();
    const std::span<const Path::Command> rhsCommands = rhs.commands();
    if (lhsCommands.size() != rhsCommands.size()) {
      return false;
    }
    const std::span<const Vector2d> lhsPoints = lhs.points();
    const std::span<const Vector2d> rhsPoints = rhs.points();
    if (lhsPoints.size() != rhsPoints.size()) {
      return false;
    }
    for (std::size_t i = 0; i < lhsCommands.size(); ++i) {
      if (lhsCommands[i].verb != rhsCommands[i].verb ||
          lhsCommands[i].pointIndex != rhsCommands[i].pointIndex ||
          lhsCommands[i].isInternal != rhsCommands[i].isInternal) {
        return false;
      }
    }
    for (std::size_t i = 0; i < lhsPoints.size(); ++i) {
      if (std::bit_cast<std::uint64_t>(lhsPoints[i].x) !=
              std::bit_cast<std::uint64_t>(rhsPoints[i].x) ||
          std::bit_cast<std::uint64_t>(lhsPoints[i].y) !=
              std::bit_cast<std::uint64_t>(rhsPoints[i].y)) {
        return false;
      }
    }
    return true;
  }

  static std::uint64_t HashPathContent(const Path& path) {
    std::uint64_t hash = 14695981039346656037ULL;
    const auto mix = [&](std::uint64_t value) {
      hash ^= value;
      hash *= 1099511628211ULL;
    };
    const std::span<const Path::Command> commands = path.commands();
    const std::span<const Vector2d> points = path.points();
    mix(commands.size());
    mix(points.size());
    for (const Path::Command& command : commands) {
      mix((static_cast<std::uint64_t>(command.verb) << 33) |
          (static_cast<std::uint64_t>(command.isInternal ? 1u : 0u) << 32) | command.pointIndex);
    }
    for (const Vector2d& point : points) {
      mix(std::bit_cast<std::uint64_t>(point.x));
      mix(std::bit_cast<std::uint64_t>(point.y));
    }
    return hash;
  }

  static bool CanCacheByEntity(const PathShape& shape) {
    return shape.sourceEntity.registry() != nullptr && shape.sourceEntity.entity() != entt::null &&
           !shape.hostFromLocal.has_value() && shape.allowDeferredGeometry;
  }

  std::shared_ptr<const Path> findByContent(std::uint64_t contentHash, const Path& path) const {
    const auto it = contentPaths.find(contentHash);
    if (it == contentPaths.end()) {
      return nullptr;
    }
    for (const std::shared_ptr<const Path>& existing : it->second) {
      if (PathsBitwiseEqual(*existing, path)) {
        return existing;
      }
    }
    return nullptr;
  }

  void cacheEntityPath(const EntityPathKey& key, const std::shared_ptr<const Path>& path) {
    if (entityPaths.size() < RenderSnapshot::kMaximumDeduplicatedPaths) {
      entityPaths.emplace(key, path);
    }
  }

  std::shared_ptr<const Path> intern(const PathShape& shape) {
    if (shape.path == nullptr || shape.path->empty()) {
      return emptyPath;
    }

    const bool canCacheByEntity = CanCacheByEntity(shape);
    const EntityPathKey entityKey{shape.sourceEntity.registry(), shape.sourceEntity.entity(),
                                  shape.path};
    if (canCacheByEntity) {
      if (const auto it = entityPaths.find(entityKey); it != entityPaths.end()) {
        return it->second;
      }
    }

    const std::uint64_t contentHash = HashPathContent(*shape.path);
    if (std::shared_ptr<const Path> existing = findByContent(contentHash, *shape.path)) {
      if (canCacheByEntity) {
        cacheEntityPath(entityKey, existing);
      }
      return existing;
    }

    auto owned = std::make_shared<const Path>(*shape.path);
    if (contentPathEntries < RenderSnapshot::kMaximumDeduplicatedPaths) {
      contentPaths[contentHash].push_back(owned);
      ++contentPathEntries;
    }
    if (canCacheByEntity) {
      cacheEntityPath(entityKey, owned);
    }
    return owned;
  }

  struct EntityImageKey {
    const Registry* registry = nullptr;
    Entity entity = entt::null;
    const std::uint8_t* dataPtr = nullptr;
    std::size_t dataSize = 0;
    int width = 0;
    int height = 0;

    bool operator==(const EntityImageKey& other) const = default;
  };

  struct EntityImageKeyHash {
    std::size_t operator()(const EntityImageKey& key) const noexcept {
      std::uint64_t hash = 14695981039346656037ULL;
      const auto mix = [&](std::uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ULL;
      };
      mix(reinterpret_cast<std::uintptr_t>(key.registry));
      mix(static_cast<std::uint64_t>(entt::to_integral(key.entity)));
      mix(reinterpret_cast<std::uintptr_t>(key.dataPtr));
      mix(static_cast<std::uint64_t>(key.dataSize));
      mix(static_cast<std::uint64_t>(key.width));
      mix(static_cast<std::uint64_t>(key.height));
      return static_cast<std::size_t>(hash ^ (hash >> 32));
    }
  };

  std::shared_ptr<const Path> emptyPath = std::make_shared<const Path>();
  std::unordered_map<EntityPathKey, std::shared_ptr<const Path>, EntityPathKeyHash> entityPaths;
  std::unordered_map<std::uint64_t, std::vector<std::shared_ptr<const Path>>> contentPaths;
  std::unordered_map<EntityImageKey, std::shared_ptr<const ImageResource>, EntityImageKeyHash>
      entityImages;
  std::size_t contentPathEntries = 0;
};

RenderSnapshotRecorder::RenderSnapshotRecorder(RenderSnapshot& snapshot,
                                               RendererInterface& offscreenFactory,
                                               std::size_t maximumCapturedFontBytes,
                                               std::size_t maximumCapturedDecorationBytes)
    : snapshot_(snapshot),
      offscreenFactory_(offscreenFactory),
      pathDeduplicator_(std::make_unique<PathDeduplicator>()) {
  snapshot_.impl_->resourceMapper.setMaximumCapturedFontBytes(maximumCapturedFontBytes);
  snapshot_.impl_->resourceMapper.setMaximumCapturedDecorationBytes(maximumCapturedDecorationBytes);
}

RenderSnapshotRecorder::~RenderSnapshotRecorder() = default;

void RenderSnapshotRecorder::draw(SVGDocument&) {}

void RenderSnapshotRecorder::draw(SVGDocument&, ParseWarningSink&) {}

int RenderSnapshotRecorder::width() const {
  return offscreenFactory_.width();
}

int RenderSnapshotRecorder::height() const {
  return offscreenFactory_.height();
}

namespace {

bool AppendSnapshotCommand(std::vector<RenderCommand>& commands, std::size_t maximumCommandCount,
                           bool& commandLimitExceeded, RenderCommand&& command) {
  if (commandLimitExceeded || commands.size() >= maximumCommandCount) {
    if (!commandLimitExceeded) {
      commandLimitExceeded = true;
      commands.clear();
      commands.shrink_to_fit();
    }
    return false;
  }
  commands.push_back(std::move(command));
  return true;
}

std::size_t AddSaturating(std::size_t lhs, std::size_t rhs) {
  return rhs > (std::numeric_limits<std::size_t>::max() - lhs)
             ? std::numeric_limits<std::size_t>::max()
             : lhs + rhs;
}

std::size_t MultiplySaturating(std::size_t lhs, std::size_t rhs) {
  if (lhs == 0 || rhs == 0) {
    return 0;
  }
  return lhs > (std::numeric_limits<std::size_t>::max() / rhs)
             ? std::numeric_limits<std::size_t>::max()
             : lhs * rhs;
}

/// Heap bytes that a copy of \p list allocates. A list within its inline capacity allocates none.
template <typename T, std::size_t N>
std::size_t SmallVectorCopyBytes(const SmallVector<T, N>& list) {
  return list.size() > N ? MultiplySaturating(std::max(list.size(), N * 2), sizeof(T)) : 0;
}

/// Total of \p parts.
std::size_t SumSaturating(std::initializer_list<std::size_t> parts) {
  std::size_t total = 0;
  for (const std::size_t part : parts) {
    total = AddSaturating(total, part);
  }
  return total;
}

std::size_t EstimatePreparedTextDrawBytes(const TextParams& params) {
#ifdef DONNER_TEXT_ENABLED
  if (!params.preparedTextDraw) {
    return 0;
  }
  std::size_t bytes = sizeof(PreparedTextDraw);
  const std::size_t runBytes = MultiplySaturating(params.preparedTextDraw->runs.size(),
                                                  sizeof(TextRun) + sizeof(SnapshotFont));
  bytes = AddSaturating(bytes, runBytes);
  for (const TextRun& run : params.preparedTextDraw->runs) {
    bytes = AddSaturating(bytes, MultiplySaturating(run.glyphs.size(), sizeof(TextGlyph)));
    bytes = AddSaturating(bytes, run.fontVariationSettings.dynamicBytes());
    for (const TextGlyph& glyph : run.glyphs) {
      if (glyph.font) {
        bytes = AddSaturating(bytes, sizeof(std::pair<std::size_t, SnapshotFont>));
      }
    }
  }
  return bytes;
#else
  (void)params;
  return 0;
#endif
}

std::size_t EstimateFontFaceSourceBytes(const std::vector<css::FontFaceSource>& sources) {
  std::size_t bytes = MultiplySaturating(sources.size(), sizeof(css::FontFaceSource));
  for (const css::FontFaceSource& source : sources) {
    bytes = AddSaturating(bytes, MultiplySaturating(source.techHints.size(), sizeof(RcString)));
  }
  return bytes;
}

/// Bytes of a copy of \p face. The font data that a source names stays shared.
std::size_t EstimateFontFaceBytes(const css::FontFace& face) {
  return SumSaturating({sizeof(css::FontFace), EstimateFontFaceSourceBytes(face.sources),
                        MultiplySaturating(face.unicodeRange.size(), sizeof(css::UnicodeRange))});
}

std::size_t EstimateTextParamsBytes(const TextParams& params) {
  std::size_t bytes = SumSaturating(
      {MultiplySaturating(params.strokeParams.dashArray.size(), sizeof(double)),
       SmallVectorCopyBytes(params.fontFamilies), EstimatePreparedTextDrawBytes(params)});
  for (const css::FontFace& face : params.fontFaces) {
    bytes = AddSaturating(bytes, EstimateFontFaceBytes(face));
  }
  return bytes;
}

/// Bytes that a captured draw of \p text owns, with the characters. Members behind a shared pointer
/// stay shared, except the font lists of pseudo-elements. Copied decorations have a limit of their
/// own.
std::size_t EstimateCapturedTextPayloadBytes(const components::ComputedTextComponent& text,
                                             const TextParams& params) {
  std::size_t bytes = SumSaturating({components::EstimateComputedTextCopyBytes(text),
                                     EstimateTextParamsBytes(params), params.spanDrawMask.size()});
  for (const components::ComputedTextComponent::TextSpan& span : text.spans) {
    bytes = AddSaturating(bytes, span.end > span.start ? span.end - span.start : 0);
    if (span.textShadows) {
      bytes =
          AddSaturating(bytes, span.textShadows->size() * sizeof(components::ResolvedTextShadow));
    }
    if (span.emphasis && span.emphasis->style.kind == TextEmphasisStyle::Kind::String) {
      bytes = AddSaturating(bytes, span.emphasis->style.text.size());
    }
  }
  const SmallVector<RcString, 1>* previous = nullptr;
  const auto addList = [&](const components::ComputedTextComponent::TextSpan& span) {
    if (HasPseudoElementFontList(span) && span.fontFamilies.get() != previous) {
      previous = span.fontFamilies.get();
      bytes = SumSaturating({bytes, sizeof(*previous), SmallVectorCopyBytes(*previous)});
    }
  };
  if (text.firstLineRootBox) {
    addList(*text.firstLineRootBox);
  }
  for (const components::ComputedTextComponent::TextSpan& span : text.spans) {
    addList(span);
  }
  return bytes;
}

}  // namespace

void RenderSnapshotRecorder::setMaximumCommandCount(std::size_t maximumCommandCount) {
  snapshot_.impl_->maximumCommandCount = maximumCommandCount;
}

void RenderSnapshotRecorder::setMaximumCapturedImageBytesForTesting(std::size_t maximumBytes) {
  snapshot_.impl_->maximumCapturedImageBytes = maximumBytes;
}

void RenderSnapshotRecorder::setMaximumCapturedTextBytesForTesting(std::size_t maximumBytes) {
  snapshot_.impl_->maximumCapturedTextBytes = maximumBytes;
}

void RenderSnapshotRecorder::setMaximumCapturedFilterBytesForTesting(std::size_t maximumBytes) {
  snapshot_.impl_->maximumCapturedFilterBytes = maximumBytes;
}

void RenderSnapshotRecorder::beginFrame(const RenderViewport& viewport) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, BeginFrameCommand{viewport});
}

void RenderSnapshotRecorder::endFrame() {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, EndFrameCommand{});
}

void RenderSnapshotRecorder::setTransform(const Transform2d& transform) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, SetTransformCommand{transform});
}

void RenderSnapshotRecorder::pushTransform(const Transform2d& transform) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, PushTransformCommand{transform});
}

void RenderSnapshotRecorder::popTransform() {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, PopTransformCommand{});
}

void RenderSnapshotRecorder::pushClip(const ResolvedClip& clip) {
  if (snapshot_.impl_->commandLimitExceeded) {
    return;
  }
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded,
                        PushClipCommand{snapshot_.impl_->resourceMapper.mapClip(clip)});
}

void RenderSnapshotRecorder::popClip() {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, PopClipCommand{});
}

void RenderSnapshotRecorder::pushIsolatedLayer(double opacity, MixBlendMode blendMode) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded,
                        PushIsolatedLayerCommand{opacity, blendMode});
}

void RenderSnapshotRecorder::popIsolatedLayer() {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, PopIsolatedLayerCommand{});
}

bool RenderSnapshotRecorder::reserveCapturedFilterPayload(
    const components::FilterGraph& filterGraph) {
  if (snapshot_.impl_->commandLimitExceeded) {
    return false;
  }
  const std::size_t payloadBytes = renderer_detail::FilterGraphCopyBytes(filterGraph);
  if (snapshot_.impl_->capturedFilterBytes > snapshot_.impl_->maximumCapturedFilterBytes ||
      payloadBytes >
          snapshot_.impl_->maximumCapturedFilterBytes - snapshot_.impl_->capturedFilterBytes) {
    snapshot_.impl_->filterPayloadLimitExceeded = true;
    snapshot_.impl_->commandLimitExceeded = true;
    snapshot_.impl_->commands.clear();
    snapshot_.impl_->commands.shrink_to_fit();
    pathDeduplicator_->entityImages.clear();
    if (auto* maskBudget = cssMaskWorkBudget()) {
      maskBudget->rejectMaskComposites();
    }
    return false;
  }
  snapshot_.impl_->capturedFilterBytes += payloadBytes;
  return true;
}

bool RenderSnapshotRecorder::supportsFilterLayers() const {
  return renderer_detail::SnapshotsRecordFilters();
}

void RenderSnapshotRecorder::pushFilterLayer(const components::FilterGraph& filterGraph,
                                             const std::optional<Box2d>& filterRegion) {
  if (!renderer_detail::SnapshotsRecordFilters() || !reserveCapturedFilterPayload(filterGraph)) {
    return;
  }
  AppendSnapshotCommand(
      snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
      snapshot_.impl_->commandLimitExceeded,
      PushFilterLayerCommand{renderer_detail::CopyFilterGraphForReplay(filterGraph), filterRegion});
}

void RenderSnapshotRecorder::popFilterLayer() {
  if (!renderer_detail::SnapshotsRecordFilters()) {
    return;
  }
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, PopFilterLayerCommand{});
}

void RenderSnapshotRecorder::pushMask(const std::optional<Box2d>& maskBounds) {
  pushMask(maskBounds, MaskType::Luminance);
}

void RenderSnapshotRecorder::pushMask(const std::optional<Box2d>& maskBounds, MaskType maskType) {
  pushMask(maskBounds, maskType, ColorInterpolation::SRGB);
}

void RenderSnapshotRecorder::pushMask(const std::optional<Box2d>& maskBounds, MaskType maskType,
                                      ColorInterpolation colorInterpolation) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded,
                        PushMaskCommand{maskBounds, maskType, colorInterpolation});
}

void RenderSnapshotRecorder::transitionMaskToContent() {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, TransitionMaskToContentCommand{});
}

void RenderSnapshotRecorder::popMask() {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, PopMaskCommand{});
}

void RenderSnapshotRecorder::pushMaskCompositeLayer(MaskComposite mode) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, PushMaskCompositeLayerCommand{mode});
}

void RenderSnapshotRecorder::popMaskCompositeLayer() {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, PopMaskCompositeLayerCommand{});
}

bool RenderSnapshotRecorder::beginPatternTile(const Box2d& tileRect,
                                              const Transform2d& targetFromPattern) {
  return AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                               snapshot_.impl_->commandLimitExceeded,
                               BeginPatternTileCommand{tileRect, targetFromPattern, std::nullopt});
}

bool RenderSnapshotRecorder::beginPatternWindow(const Box2d& windowRect,
                                                const Transform2d& targetFromWindow,
                                                const Vector2i& rasterSize) {
  return AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                               snapshot_.impl_->commandLimitExceeded,
                               BeginPatternTileCommand{windowRect, targetFromWindow, rasterSize});
}

void RenderSnapshotRecorder::endPatternTile(bool forStroke, std::optional<std::uint64_t> spanSlot) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded,
                        EndPatternTileCommand{forStroke, spanSlot});
}

void RenderSnapshotRecorder::setPaint(const PaintParams& paint) {
  if (snapshot_.impl_->commandLimitExceeded) {
    return;
  }
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded,
                        SetPaintCommand{snapshot_.impl_->resourceMapper.mapPaintParams(paint)});
}

void RenderSnapshotRecorder::drawPath(const PathShape& path, const StrokeParams& stroke) {
  if (snapshot_.impl_->commandLimitExceeded) {
    return;
  }
  // INVARIANT: The command owns its path and drops the source entity, because the source registry
  // can be gone at replay. Repeated draws share one copy of the path.
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded,
                        DrawPathCommand{pathDeduplicator_->intern(path), path.fillRule, stroke});
}

void RenderSnapshotRecorder::drawRect(const Box2d& rect, const StrokeParams& stroke) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, DrawRectCommand{rect, stroke});
}

void RenderSnapshotRecorder::drawEllipse(const Box2d& bounds, const StrokeParams& stroke) {
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, DrawEllipseCommand{bounds, stroke});
}

void RenderSnapshotRecorder::drawImage(const ImageResource& image, const ImageParams& params) {
  if (snapshot_.impl_->commandLimitExceeded) {
    return;
  }
  std::shared_ptr<const ImageResource> sharedImage;
  const bool cacheable = params.sourceEntity.valid();
  PathDeduplicator::EntityImageKey key;
  if (cacheable) {
    key = PathDeduplicator::EntityImageKey{
        .registry = params.sourceEntity.registry(),
        .entity = params.sourceEntity.entity(),
        .dataPtr = image.data.data(),
        .dataSize = image.data.size(),
        .width = image.width,
        .height = image.height,
    };
    if (const auto it = pathDeduplicator_->entityImages.find(key);
        it != pathDeduplicator_->entityImages.end()) {
      sharedImage = it->second;
    }
  }
  if (sharedImage == nullptr) {
    const std::size_t payloadBytes = image.data.size();
    if (payloadBytes >
        snapshot_.impl_->maximumCapturedImageBytes - snapshot_.impl_->capturedImageBytes) {
      snapshot_.impl_->imagePayloadLimitExceeded = true;
      snapshot_.impl_->commandLimitExceeded = true;
      snapshot_.impl_->commands.clear();
      snapshot_.impl_->commands.shrink_to_fit();
      pathDeduplicator_->entityImages.clear();
      if (auto* maskBudget = cssMaskWorkBudget()) {
        maskBudget->rejectMaskComposites();
      }
      return;
    }
    snapshot_.impl_->capturedImageBytes += payloadBytes;
    sharedImage = std::make_shared<const ImageResource>(image);
    if (cacheable) {
      pathDeduplicator_->entityImages.emplace(key, sharedImage);
    }
  }
  ImageParams snapshotParams = params;
  // INVARIANT: A replayed command carries no handle into the live registry, or a backend caches the
  // image on an entity that can be gone.
  snapshotParams.sourceEntity = EntityHandle();
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded,
                        DrawImageCommand{std::move(sharedImage), std::move(snapshotParams)});
}

bool RenderSnapshotRecorder::reserveCapturedTextPayload(
    const components::ComputedTextComponent& text, const TextParams& params) {
  if (snapshot_.impl_->commandLimitExceeded) {
    return false;
  }
  const std::size_t payloadBytes = EstimateCapturedTextPayloadBytes(text, params);
  if (snapshot_.impl_->capturedTextBytes > snapshot_.impl_->maximumCapturedTextBytes ||
      payloadBytes >
          snapshot_.impl_->maximumCapturedTextBytes - snapshot_.impl_->capturedTextBytes) {
    snapshot_.impl_->textPayloadLimitExceeded = true;
    snapshot_.impl_->commandLimitExceeded = true;
    snapshot_.impl_->commands.clear();
    snapshot_.impl_->commands.shrink_to_fit();
    pathDeduplicator_->entityImages.clear();
    if (auto* maskBudget = cssMaskWorkBudget()) {
      maskBudget->rejectMaskComposites();
    }
    return false;
  }
  snapshot_.impl_->capturedTextBytes += payloadBytes;
  return true;
}

void RenderSnapshotRecorder::drawText(Registry& sourceRegistry,
                                      const components::ComputedTextComponent& text,
                                      const TextParams& params) {
  if (!reserveCapturedTextPayload(text, params)) {
    return;
  }
  DrawTextCommand command;
  command.fontDomain = snapshot_.impl_->resourceMapper.captureTextDomain(sourceRegistry);
  command.text = snapshot_.impl_->resourceMapper.mapComputedText(sourceRegistry, text,
                                                                 command.fontDomain.has_value());
  command.params = params;
  command.params.fontFaces = {};
  command.params.spanDrawMask = {};
  command.params.shouldCancel = {};
  command.params.textRootEntity = entt::null;
  command.fontFaces.assign(params.fontFaces.begin(), params.fontFaces.end());
  command.spanDrawMask.assign(params.spanDrawMask.begin(), params.spanDrawMask.end());
#ifdef DONNER_TEXT_ENABLED
  const auto captureFont = [&](FontHandle font) {
    return command.fontDomain ? snapshot_.impl_->resourceMapper.captureFont(sourceRegistry, font)
                              : SnapshotFont();
  };
  if (params.preparedTextDraw) {
    // INVARIANT: Replace every font handle of the source registry, which can be gone at replay.
    auto prepared = std::make_shared<PreparedTextDraw>(*params.preparedTextDraw);
    CaptureCustomEmphasisFonts(sourceRegistry, command.fontDomain.has_value(), *prepared, params,
                               command.text.spans, captureFont);
    command.preparedFonts.reserve(prepared->runs.size());
    size_t glyphOrdinal = 0;
    for (TextRun& run : prepared->runs) {
      command.preparedFonts.push_back(captureFont(run.font));
      run.font = FontHandle();
      for (TextGlyph& glyph : run.glyphs) {
        if (glyph.font) {
          command.preparedGlyphFonts.emplace_back(glyphOrdinal, captureFont(glyph.font));
          glyph.font = FontHandle();
        }
        ++glyphOrdinal;
      }
    }
    command.params.preparedTextDraw = std::move(prepared);
  }
  command.params.svgGlyphSelector = nullptr;
  if (params.svgGlyphSelector && command.fontDomain) {
    // INVARIANT: Share a glyph selection only between draws with a font domain. A draw without one
    // replays in a temporary registry, whose font entities mean nothing to another draw.
    auto& roots = snapshot_.impl_->svgGlyphRoots;
    const auto [root, inserted] = roots.try_emplace(params.svgGlyphSelector.get(),
                                                    snapshot_.impl_->recordedSvgGlyphRoots.size());
    if (inserted) {
      snapshot_.impl_->recordedSvgGlyphRoots.push_back(params.svgGlyphSelector);
      for (const auto& [font, glyphIndex] : params.svgGlyphSelector->selectionOrder()) {
        command.svgGlyphOrder.emplace_back(captureFont(font), glyphIndex);
      }
    }
    command.svgGlyphRoot = root->second;
  }
#endif
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, std::move(command));
}

RendererBitmap RenderSnapshotRecorder::takeSnapshot() const {
  return RendererBitmap();
}

RendererFilterPreparationBudget* RenderSnapshotRecorder::filterPreparationBudget() {
  return offscreenFactory_.filterPreparationBudget();
}

RendererCssMaskWorkBudget* RenderSnapshotRecorder::cssMaskWorkBudget() {
  return offscreenFactory_.cssMaskWorkBudget();
}

RendererTextMaterializationBudget* RenderSnapshotRecorder::textMaterializationBudget() {
  return offscreenFactory_.textMaterializationBudget();
}

void RenderSnapshotRecorder::recordLostContent() {
  // INVARIANT: Only the replay counts the loss. It knows whether a clip or a paint hides the loss.
  // A driver that saw the count now would clear a mask that is complete.
  AppendSnapshotCommand(snapshot_.impl_->commands, snapshot_.impl_->maximumCommandCount,
                        snapshot_.impl_->commandLimitExceeded, RecordLostContentCommand{});
}

std::unique_ptr<RendererInterface> RenderSnapshotRecorder::createOffscreenInstance() const {
  return offscreenFactory_.createOffscreenInstance();
}

}  // namespace donner::svg
