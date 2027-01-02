#pragma once
/// @file
/// The game world: entities with stable IDs, names, a parent/child tree and transforms.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Utils.h"
#include "donner/engine/core/StateHash.h"
#include "donner/engine/core/Transforms.h"

namespace donner::engine {

/// An entity ID that stays the same across save, load, play sessions and replays. Zero is
/// invalid. Runtime entities of a \ref World are handed out IDs that are never reused.
struct StableId {
  uint64_t value = 0;  //!< The numeric ID.

  /// True for a non-zero ID.
  bool isValid() const { return value != 0; }

  /// Ordering.
  auto operator<=>(const StableId&) const = default;
  /// Equality.
  bool operator==(const StableId&) const = default;

  /// Output as `#value`.
  friend std::ostream& operator<<(std::ostream& os, const StableId& id) {
    return os << "#" << id.value;
  }
};

/**
 * Entities of a game, stored in an EnTT registry.
 *
 * Every entity created through the world has a \ref StableId, a name (possibly empty), an optional
 * parent and any number of children. Games attach their own components through \ref registry.
 * Transforms are local (\ref Transform2D or \ref Transform3D); \ref updateTransforms computes
 * world transforms down the tree.
 *
 * ```
 * World world;
 * const Entity ship = world.create("ship");
 * world.registry().emplace<Transform2D>(ship, Transform2D{.position = {10, 20}});
 * const Entity gun = world.create("gun", ship);
 * world.registry().emplace<Transform2D>(gun, Transform2D{.position = {0, -5}});
 * world.updateTransforms();
 * ```
 */
class World {
public:
  /// Most entities a world holds.
  static constexpr size_t kMaxEntities = 1u << 20;
  /// Deepest parent chain accepted by \ref setParent.
  static constexpr size_t kMaxDepth = 256;

  /// Creates an empty world.
  World();
  ~World();

  World(const World&) = delete;
  World& operator=(const World&) = delete;
  /// Move constructor. A moved-from world may only be assigned to or destroyed.
  World(World&&) noexcept;
  /// Move assignment.
  World& operator=(World&&) noexcept;

  /**
   * Creates an entity with the next free stable ID.
   *
   * @param name Name, need not be unique.
   * @param parent Optional parent; must be a valid entity of this world.
   * @return The entity, or `std::nullopt` when \ref kMaxEntities is reached or the parent is
   *   invalid.
   */
  std::optional<Entity> create(std::string_view name = {},
                               std::optional<Entity> parent = std::nullopt);

  /**
   * Creates an entity with a given stable ID, for loading saved scenes.
   *
   * @param id ID to use; must be valid and not in use.
   * @param name Name.
   * @param parent Optional parent.
   * @return The entity, or `std::nullopt` if the ID is invalid or taken, the parent is invalid,
   *   or the world is full.
   */
  std::optional<Entity> createWithId(StableId id, std::string_view name = {},
                                     std::optional<Entity> parent = std::nullopt);

  /// Destroys an entity and all of its descendants. Invalid entities are ignored.
  void destroy(Entity entity);

  /// True if \p entity is alive in this world.
  bool valid(Entity entity) const;

  /// Number of live entities.
  size_t size() const { return byId_.size(); }

  /// Finds an entity by stable ID.
  std::optional<Entity> find(StableId id) const;

  /// Returns the first entity with this name in stable ID order.
  std::optional<Entity> findByName(std::string_view name) const;

  /// Stable ID of an entity, or an invalid ID for an invalid entity.
  StableId id(Entity entity) const;

  /// Name of an entity; empty for an invalid entity.
  const std::string& name(Entity entity) const UTILS_LIFETIME_BOUND;

  /// Renames an entity.
  void setName(Entity entity, std::string_view name);

  /**
   * Moves \p child under \p parent, appended after the existing children. Local transforms are
   * kept, so the world position changes with the new parent.
   *
   * @param child Entity to move.
   * @param parent New parent, or `std::nullopt` for the root.
   * @return False if either entity is invalid, the move would make a cycle, or the tree would
   *   exceed \ref kMaxDepth.
   */
  bool setParent(Entity child, std::optional<Entity> parent);

  /// Parent of an entity, if any.
  std::optional<Entity> parent(Entity entity) const;

  /// Children of an entity in order; empty for an invalid entity.
  const std::vector<Entity>& children(Entity entity) const UTILS_LIFETIME_BOUND;

  /// Entities without a parent, in stable ID order.
  std::vector<Entity> roots() const;

  /// All entities ordered by stable ID.
  std::vector<Entity> entitiesById() const;

  /**
   * Recomputes world transforms down the tree. Every entity gets a \ref WorldTransform3D; an
   * entity whose chain to the root has only 2D transforms (or none) also gets a
   * \ref WorldTransform2D. An entity without a local transform takes its parent's world transform
   * (identity at the root).
   */
  void updateTransforms();

  /// World transform of a 2D entity, valid after \ref updateTransforms.
  std::optional<Transform2d> worldFromLocal2D(Entity entity) const;

  /// World transform of a 2D or 3D entity, valid after \ref updateTransforms.
  std::optional<Matrix4d> worldFromLocal3D(Entity entity) const;

  /// Function that adds one component's contribution to a state hash.
  using ComponentHasher = std::function<void(const Registry&, Entity, StateHasher&)>;

  /**
   * Includes a component type in \ref stateHash. Registering the same name again replaces the
   * earlier function.
   *
   * @tparam T Component type.
   * @param name Name mixed into the hash, so that two components with equal bytes differ.
   * @param hash Adds the fields of a component that matter for determinism.
   */
  template <typename T>
  void registerHashedComponent(std::string name, std::function<void(const T&, StateHasher&)> hash) {
    setComponentHasher(
        std::move(name),
        [hash = std::move(hash)](const Registry& registry, Entity entity, StateHasher& hasher) {
          if (const T* component = registry.try_get<T>(entity)) {
            hasher.addBool(true);
            hash(*component, hasher);
          } else {
            hasher.addBool(false);
          }
        });
  }

  /**
   * Hash of the simulation state: for each entity in stable ID order, its ID, name, parent ID,
   * local transforms and every registered component. World transforms are derived and not hashed.
   */
  uint64_t stateHash() const;

  /// The ID \ref create hands out next.
  StableId nextId() const { return StableId{nextId_}; }

  /// The underlying registry, for game components. Entities must be created and destroyed through
  /// the world so that IDs and the tree stay consistent.
  Registry& registry() UTILS_LIFETIME_BOUND { return *registry_; }

  /// The underlying registry, read-only.
  const Registry& registry() const UTILS_LIFETIME_BOUND { return *registry_; }

private:
  void setComponentHasher(std::string name, ComponentHasher hasher);
  std::optional<Entity> createInternal(uint64_t id, std::string_view name,
                                       std::optional<Entity> parent);
  void detach(Entity entity);

  std::unique_ptr<Registry> registry_;
  std::map<uint64_t, Entity> byId_;
  std::vector<std::pair<std::string, ComponentHasher>> hashers_;
  uint64_t nextId_ = 1;
};

}  // namespace donner::engine
