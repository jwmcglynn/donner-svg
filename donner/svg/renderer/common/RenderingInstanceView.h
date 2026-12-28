#pragma once
/// @file

#include <cstddef>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/svg/components/RenderingInstanceComponent.h"

namespace donner::svg {

/// A view containing a list of \ref components::RenderingInstanceComponent which can be iterated
/// over.
///
/// The view snapshots the entity IDs it will visit at construction time. This lets the caller
/// safely mutate the underlying \ref components::RenderingInstanceComponent storage during
/// iteration - for example, a filter-graph pre-pass that calls
/// `RenderingContext::createFeImageShadowTree`, which emplaces new rendering instances and sorts
/// the whole pool. Iterating over live entt iterators across such mutation would be undefined
/// behaviour; iterating a snapshot of entity IDs is stable, and each component access re-reads
/// from storage using `storage.get(entity)`.
struct RenderingInstanceView {
public:
  /// The type of the storage used to store the components.
  using StorageType = entt::storage<components::RenderingInstanceComponent>;

  /**
   * Constructor, takes a registry and snapshots every entity that currently has a \ref
   * components::RenderingInstanceComponent, in storage iteration order.
   *
   * @param registry The registry to use.
   */
  explicit RenderingInstanceView(Registry& registry)
      : storage_(registry.storage<components::RenderingInstanceComponent>()) {
    entities_.reserve(storage_.size());
    for (auto it = storage_.begin(), end = storage_.end(); it != end; ++it) {
      entities_.push_back(entt::to_entity(storage_, *it));
    }
    end_ = entities_.size();
  }

  /**
   * Constructor taking an explicit ordered list of entities to iterate. The view copies the list;
   * subsequent storage mutations do not affect iteration. Entities must all currently have a \ref
   * components::RenderingInstanceComponent - `get()` will dereference via storage lookup.
   *
   * @param registry The registry to use.
   * @param entities Ordered entity list to iterate.
   */
  RenderingInstanceView(Registry& registry, std::span<const Entity> entities)
      : storage_(registry.storage<components::RenderingInstanceComponent>()),
        entities_(entities.begin(), entities.end()),
        end_(entities_.size()),
        fullSnapshot_(false) {}

  /// Destructor.
  ~RenderingInstanceView() = default;

  // Moveable and copyable on construction only.
  /// Copy constructor.
  RenderingInstanceView(const RenderingInstanceView&) = default;
  /// Move constructor.
  RenderingInstanceView(RenderingInstanceView&&) = default;
  RenderingInstanceView& operator=(const RenderingInstanceView&) = delete;
  RenderingInstanceView& operator=(RenderingInstanceView&&) = delete;

  /**
   * A view of every instance in \p registry, to find content that is outside this view. This view
   * itself when it is complete already. Otherwise it is taken on first use and kept, so that one
   * traversal lists the instances once. Instances added after that are not in it: the driver
   * prepares filters, which adds instances, before it takes the view that it traverses.
   *
   * Callers share the cursor, so each must restore the position that it found.
   *
   * @param registry The registry of this view.
   * @param workCounter Counter for \ref countWorkIn of a view that this call takes, or null.
   */
  RenderingInstanceView& fullSnapshot(Registry& registry, std::size_t* workCounter) {
    if (fullSnapshot_) {
      return *this;
    }
    if (completeView_ == nullptr) {
      completeView_ = std::make_shared<RenderingInstanceView>(registry);
      completeView_->countWorkIn(workCounter);
    }
    return *completeView_;
  }

  /// Optional non-owning callback that terminates iteration early when returning true.
  using StopPredicate = bool (*)(const void*);

  /// Configure an optional callback that causes \ref done() to return true early.
  void setStopPredicate(StopPredicate predicate, const void* context) {
    stopPredicate_ = predicate;
    stopContext_ = context;
  }

  /**
   * Counts the entities that this view holds, and those that it visits to find another, for
   * diagnostics.
   *
   * @param counter Counter to add to, which must outlive the view. Null to count nothing.
   */
  void countWorkIn(std::size_t* counter) {
    workCounter_ = counter;
    countWork(entities_.size());
  }

  /// Returns true if the view has no more elements or the stop predicate fired.
  bool done() const {
    return current_ == end_ || (stopPredicate_ != nullptr && stopPredicate_(stopContext_));
  }

  /**
   * Advances the view to the next element.
   *
   * @pre List has elements remaining (`current_ < end_`).
   */
  void advance() {
    assert(current_ < end_);
    ++current_;
  }

  /// Returns the current entity.
  Entity currentEntity() const {
    assert(current_ < end_);
    return entities_[current_];
  }

  /// Opaque iterator state returned by \ref save and consumed by \ref restore.
  struct SavedState {
    size_t current;  ///< Saved index into the snapshot entity list.
  };

  /// Saves the current state.
  SavedState save() const { return {current_}; }

  /// Restores the state.
  void restore(const SavedState& state) { current_ = state.current; }

  /**
   * Seek to an entity anywhere in this snapshot, preserving the cursor if it is absent. The first
   * call indexes the snapshot, and the later ones take constant time.
   *
   * @param entity Entity to locate.
   * @returns True if the entity is present and the cursor was moved to it.
   */
  bool seek(Entity entity) {
    if (positions_ == nullptr) {
      indexPositions();
    }
    countWork(1);
    const auto it = positions_->find(entity);
    if (it == positions_->end()) {
      return false;
    }
    current_ = it->second;
    return true;
  }

  /// Returns the current component.
  const components::RenderingInstanceComponent& get() const {
    assert(current_ < end_);
    return storage_.get(entities_[current_]);
  }

private:
  void indexPositions() {
    auto positions = std::make_shared<std::unordered_map<Entity, size_t>>();
    positions->reserve(entities_.size());
    for (size_t i = 0; i < entities_.size(); ++i) {
      positions->try_emplace(entities_[i], i);
    }
    countWork(entities_.size());
    positions_ = std::move(positions);
  }

  void countWork(std::size_t entities) const {
    if (workCounter_ != nullptr) {
      *workCounter_ += entities;
    }
  }

  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
  StorageType& storage_;          //!< The storage containing the components.
  std::vector<Entity> entities_;  //!< Snapshot of entity IDs in iteration order.
  /// Index of each entity in \ref entities_, null before the first \ref seek. Copies share it.
  std::shared_ptr<const std::unordered_map<Entity, size_t>> positions_;
  /// The view that \ref fullSnapshot took, or null.
  std::shared_ptr<RenderingInstanceView> completeView_;
  size_t current_ = 0;        //!< Index into \ref entities_ of the current element.
  size_t end_ = 0;            //!< One past the last valid index.
  bool fullSnapshot_ = true;  //!< Whether all rendering instances were captured at construction.
  StopPredicate stopPredicate_ = nullptr;  //!< Optional early-termination callback.
  const void* stopContext_ = nullptr;      //!< Context pointer passed to \ref stopPredicate_.
  std::size_t* workCounter_ = nullptr;     //!< Optional diagnostic of \ref countWorkIn.
};

}  // namespace donner::svg
