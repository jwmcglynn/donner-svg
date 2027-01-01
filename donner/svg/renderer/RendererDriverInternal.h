#pragma once
/// @file

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/css/Color.h"
#include "donner/svg/components/FontPaintDependenciesComponent.h"
#include "donner/svg/components/FontResourceGraph.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/shape/ShapeSystem.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/resources/FontManager.h"

/// Helpers that the source files of \ref donner::svg::RendererDriver share.
namespace donner::svg::renderer_detail {

/**
 * Deliver one render warning to the host's sink, or print it to stderr only in verbose mode.
 *
 * @param warningSink Host destination, or null when the host did not provide one.
 * @param verbose Whether warnings without a host destination are printed.
 * @param warning The warning to deliver.
 */
void ReportRenderWarning(ParseWarningSink* warningSink, bool verbose, ParseDiagnostic&& warning);

/// The color that `currentColor` resolves to with \p properties.
css::RGBA ResolvedCurrentColor(const PropertyRegistry& properties);

/// Object bounding box of \p handle that objectBoundingBox effects use. \p shapeBudget, when given,
/// bounds the work of measuring shape geometry.
std::optional<Box2d> RenderingObjectBoundingBox(
    Registry& registry, EntityHandle handle,
    components::CircleClipGeometryBudget* shapeBudget = nullptr);

/// Draw order of the last rendered instance in \p instance's subtree, itself when it has none.
int SubtreeLastDrawOrder(Registry& registry,
                         const components::RenderingInstanceComponent& instance);

/// Draw order through which \p instance's output depends on rendered instances: its subtree and
/// the mask, marker and pattern content drawn for it. That content can come after the subtree.
int ContentLastDrawOrder(Registry& registry,
                         const components::RenderingInstanceComponent& instance);

/**
 * Snapshot of the rendering instances to draw, in draw order.
 *
 * @param registry Registry with the prepared render tree.
 * @param range First and last instance to draw, or no value for every instance.
 * @param excluded Instances to leave out, sorted.
 */
std::vector<Entity> CollectRenderingSlice(Registry& registry,
                                          std::optional<std::pair<Entity, Entity>> range,
                                          std::span<const Entity> excluded);

/// Revisions of a sub-document that the renderer lays out at several occurrence sizes.
///
/// A viewBox-less source can be drawn at several sizes in one frame. The renderer changes its
/// canvas for layout, which advances the document revision without editing the artwork. Only
/// adjacent renderer-owned viewport changes are coalesced. A different revision, even one produced
/// by an explicit setCanvasSize from the caller, starts a new content generation.
struct FilterImageOccurrenceViewport {
  std::uint64_t contentRevision;   ///< Revision of the artwork.
  std::uint64_t viewportRevision;  ///< Revision after the renderer's last viewport change.
};

/// The revision of the artwork in \p registry's document, which is at revision \p current.
std::uint64_t FilterImageContentRevision(const Registry& registry, std::uint64_t current);

/// Record which font state @p paint's dependencies were captured under.
inline void StampFontIdentity(const FontManager* manager,
                              components::FontPaintDependenciesComponent& paint) {
  paint.fontResourceRevision = manager ? manager->fontResourceRevision() : 0;
  paint.hostFontKey = manager ? manager->hostFontKey() : 0;
}

/// Records the fonts that are looked up while an instance is prepared or painted.
class CapturePaintFontDependencies {
public:
  CapturePaintFontDependencies(Registry& registry, Entity host, bool preparesReferences)
      : registry_(registry),
        host_(host),
        manager_(registry.ctx().find<FontManager>()),
        preparesReferences_(preparesReferences) {
    if (manager_) {
      capture_.emplace(*manager_, dependencies_);
    }
  }

  ~CapturePaintFontDependencies() {
    capture_.reset();
    if (!registry_.valid(host_)) {
      return;
    }
    auto& paint = registry_.get_or_emplace<components::FontPaintDependenciesComponent>(host_);
    const bool preparationChanged = preparesReferences_ && !paint.prepared;
    if (preparationChanged || !dependencies_.empty()) {
      StampFontIdentity(manager_, paint);
    }
    const auto before = paint.fontDependencies;
    paint.prepared |= preparesReferences_;
    for (const auto& dependency : dependencies_) {
      const auto existing = std::find_if(
          paint.fontDependencies.begin(), paint.fontDependencies.end(), [&](const auto& face) {
            return face.family == dependency.family && face.request == dependency.request;
          });
      if (existing == paint.fontDependencies.end()) {
        paint.fontDependencies.push_back(dependency);
      } else {
        *existing = dependency;
      }
    }
    if (preparationChanged || before != paint.fontDependencies) {
      components::InvalidateFontResourcePreparation(registry_);
    }
  }

private:
  Registry& registry_;
  Entity host_;
  FontManager* manager_;
  bool preparesReferences_;
  std::vector<FontFaceDependency> dependencies_;
  std::optional<FontManager::DependencyCapture> capture_;
};

/// Whether \p values has \p target.
template <typename T>
bool VectorContains(const std::vector<T>& values, const std::type_identity_t<T>& target) {
  return std::find(values.begin(), values.end(), target) != values.end();
}

/// Appends \p target unless \p values has it, and returns whether it did.
template <typename T>
bool VectorInsertUnique(std::vector<T>& values, const std::type_identity_t<T>& target) {
  if (VectorContains(values, target)) {
    return false;
  }
  values.push_back(target);
  return true;
}

/// Removes the first \p target from \p values.
template <typename T>
void VectorEraseValue(std::vector<T>& values, const std::type_identity_t<T>& target) {
  const auto it = std::find(values.begin(), values.end(), target);
  if (it != values.end()) {
    values.erase(it);
  }
}

/// Calls @p visit with the mask, marker and pattern content drawn for @p instance. That content is
/// instantiated once, under the first element that draws it, and shared by every later element
/// that draws the same marker, mask or pattern.
template <typename Visit>
void ForEachDrawnContent(const components::RenderingInstanceComponent& instance, Visit&& visit) {
  instance.forEachDrawnContent(std::forward<Visit>(visit));
}

/// The offscreen instances that `<feImage>` fragments of earlier frames left in the render tree,
/// sorted. The main pass must not draw them.
std::vector<Entity> CollectOffscreenFeImageShadowEntities(Registry& registry);

/// Whether the canvas background is painted below the root's filter rather than inside it.
bool RootBackgroundIsBelowFilter(Registry& registry,
                                 const components::RenderingInstanceComponent& instance);

/// Returns the object bounding box that the filter region of an instance resolves against.
using FilterObjectBoundsSource =
    std::function<std::optional<Box2d>(Entity, const components::RenderingInstanceComponent&)>;

/// What a filtered instance can paint.
struct FilterOutputBounds {
  std::optional<Box2d> region;          ///< Filter region in the space of the instance.
  const char* unknownReason = nullptr;  ///< Why the output has no known bounds, or null.
};

/**
 * Bounds of the output of \p instance's filter. With neither a region nor a reason the filter hides
 * the instance.
 *
 * @param registry Registry with the prepared render tree.
 * @param entity Entity of \p instance.
 * @param instance Instance with a resolved filter.
 * @param objectBounds Source of the object bounding box. The output is unknown without it.
 */
FilterOutputBounds BoundFilterOutput(Registry& registry, Entity entity,
                                     const components::RenderingInstanceComponent& instance,
                                     const FilterObjectBoundsSource& objectBounds);

/**
 * Bounds of what each instance of \p filtered passes to its own filter: its subtree without its
 * clip path, mask and filter, in the space of the instance. The box is infinite for content that
 * has no known bounds, such as markers, a CSS filter function on a descendant or an element that
 * lost something to a limit, and once the scan reaches its work limit. It is empty for an instance
 * that draws nothing.
 *
 * @param registry Registry with the prepared render tree.
 * @param entities Instances to draw, in draw order.
 * @param filtered Instances of \p entities to measure.
 * @param objectBounds Source of the object bounding box for filters on descendants.
 * @return One box for each instance of \p filtered.
 */
std::vector<Box2d> MeasureFilterInputs(Registry& registry, std::span<const Entity> entities,
                                       std::span<const Entity> filtered,
                                       const FilterObjectBoundsSource& objectBounds);

}  // namespace donner::svg::renderer_detail
