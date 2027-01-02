#include "donner/engine/core/World.h"

#include <algorithm>
#include <utility>

namespace donner::engine {
namespace {

/// Identity and tree links of every world entity.
struct EntityInfo {
  uint64_t id = 0;
  std::string name;
  Entity parent = entt::null;
  std::vector<Entity> children;
};

const std::string kEmptyName;
const std::vector<Entity> kNoChildren;

void HashTransform2D(const Transform2D& t, StateHasher& hasher) {
  hasher.addDouble(t.position.x);
  hasher.addDouble(t.position.y);
  hasher.addDouble(t.rotationRadians);
  hasher.addDouble(t.scale.x);
  hasher.addDouble(t.scale.y);
}

void HashTransform3D(const Transform3D& t, StateHasher& hasher) {
  for (const double v : {t.position.x, t.position.y, t.position.z, t.rotation.x, t.rotation.y,
                         t.rotation.z, t.rotation.w, t.scale.x, t.scale.y, t.scale.z}) {
    hasher.addDouble(v);
  }
}

}  // namespace

World::World() : registry_(std::make_unique<Registry>()) {}

World::~World() = default;

World::World(World&&) noexcept = default;

World& World::operator=(World&&) noexcept = default;

std::optional<Entity> World::create(std::string_view name, std::optional<Entity> parent) {
  return createInternal(nextId_, name, parent);
}

std::optional<Entity> World::createWithId(StableId id, std::string_view name,
                                          std::optional<Entity> parent) {
  if (!id.isValid() || byId_.contains(id.value)) {
    return std::nullopt;
  }
  return createInternal(id.value, name, parent);
}

std::optional<Entity> World::createInternal(uint64_t id, std::string_view name,
                                            std::optional<Entity> parent) {
  if (byId_.size() >= kMaxEntities || id == 0 || id == UINT64_MAX) {
    return std::nullopt;
  }
  if (parent.has_value() && !valid(*parent)) {
    return std::nullopt;
  }
  if (parent.has_value()) {
    size_t depth = 1;
    for (std::optional<Entity> p = parent; p.has_value(); p = this->parent(*p)) {
      if (++depth > kMaxDepth) {
        return std::nullopt;
      }
    }
  }

  const Entity entity = registry_->create();
  EntityInfo& info = registry_->emplace<EntityInfo>(entity);
  info.id = id;
  info.name = std::string(name);
  byId_.emplace(id, entity);
  nextId_ = std::max(nextId_, id + 1);
  if (parent.has_value()) {
    info.parent = *parent;
    registry_->get<EntityInfo>(*parent).children.push_back(entity);
  }
  return entity;
}

void World::destroy(Entity entity) {
  if (!valid(entity)) {
    return;
  }
  detach(entity);
  std::vector<Entity> pending{entity};
  while (!pending.empty()) {
    const Entity current = pending.back();
    pending.pop_back();
    const EntityInfo& info = registry_->get<EntityInfo>(current);
    pending.insert(pending.end(), info.children.begin(), info.children.end());
    byId_.erase(info.id);
    registry_->destroy(current);
  }
}

void World::detach(Entity entity) {
  EntityInfo& info = registry_->get<EntityInfo>(entity);
  if (info.parent == entt::null) {
    return;
  }
  std::vector<Entity>& siblings = registry_->get<EntityInfo>(info.parent).children;
  siblings.erase(std::remove(siblings.begin(), siblings.end(), entity), siblings.end());
  info.parent = entt::null;
}

bool World::valid(Entity entity) const {
  return registry_->valid(entity) && registry_->all_of<EntityInfo>(entity);
}

std::optional<Entity> World::find(StableId id) const {
  const auto it = byId_.find(id.value);
  if (it == byId_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<Entity> World::findByName(std::string_view name) const {
  for (const auto& [id, entity] : byId_) {
    if (registry_->get<EntityInfo>(entity).name == name) {
      return entity;
    }
  }
  return std::nullopt;
}

StableId World::id(Entity entity) const {
  if (!valid(entity)) {
    return StableId{};
  }
  return StableId{registry_->get<EntityInfo>(entity).id};
}

const std::string& World::name(Entity entity) const {
  if (!valid(entity)) {
    return kEmptyName;
  }
  return registry_->get<EntityInfo>(entity).name;
}

void World::setName(Entity entity, std::string_view name) {
  if (valid(entity)) {
    registry_->get<EntityInfo>(entity).name = std::string(name);
  }
}

bool World::setParent(Entity child, std::optional<Entity> parent) {
  if (!valid(child) || (parent.has_value() && !valid(*parent))) {
    return false;
  }
  if (parent.has_value()) {
    // Refuse cycles and over-deep trees: walk up from the new parent.
    size_t depth = 1;
    for (std::optional<Entity> p = parent; p.has_value(); p = this->parent(*p)) {
      if (*p == child || ++depth > kMaxDepth) {
        return false;
      }
    }
    // The moved subtree keeps its own height below the child.
    size_t subtreeHeight = 0;
    std::vector<std::pair<Entity, size_t>> pending{{child, 0}};
    while (!pending.empty()) {
      const auto [current, level] = pending.back();
      pending.pop_back();
      subtreeHeight = std::max(subtreeHeight, level);
      for (const Entity c : registry_->get<EntityInfo>(current).children) {
        pending.emplace_back(c, level + 1);
      }
    }
    if (depth + subtreeHeight > kMaxDepth) {
      return false;
    }
  }

  detach(child);
  if (parent.has_value()) {
    registry_->get<EntityInfo>(child).parent = *parent;
    registry_->get<EntityInfo>(*parent).children.push_back(child);
  }
  return true;
}

std::optional<Entity> World::parent(Entity entity) const {
  if (!valid(entity)) {
    return std::nullopt;
  }
  const Entity p = registry_->get<EntityInfo>(entity).parent;
  if (p == entt::null) {
    return std::nullopt;
  }
  return p;
}

const std::vector<Entity>& World::children(Entity entity) const {
  if (!valid(entity)) {
    return kNoChildren;
  }
  return registry_->get<EntityInfo>(entity).children;
}

std::vector<Entity> World::roots() const {
  std::vector<Entity> result;
  for (const auto& [id, entity] : byId_) {
    if (registry_->get<EntityInfo>(entity).parent == entt::null) {
      result.push_back(entity);
    }
  }
  return result;
}

std::vector<Entity> World::entitiesById() const {
  std::vector<Entity> result;
  result.reserve(byId_.size());
  for (const auto& [id, entity] : byId_) {
    result.push_back(entity);
  }
  return result;
}

void World::updateTransforms() {
  struct Pending {
    Entity entity;
    std::optional<Transform2d> parentWorld2D;
    Matrix4d parentWorld3D;
  };

  std::vector<Pending> pending;
  for (const Entity root : roots()) {
    pending.push_back({root, Transform2d(), Matrix4d::Identity()});
  }

  while (!pending.empty()) {
    Pending current = std::move(pending.back());
    pending.pop_back();
    const Entity entity = current.entity;

    std::optional<Transform2d> world2D = current.parentWorld2D;
    Matrix4d world3D = current.parentWorld3D;
    if (const Transform2D* local = registry_->try_get<Transform2D>(entity)) {
      const Transform2d parentFromLocal = local->parentFromLocal();
      if (world2D.has_value()) {
        world2D = parentFromLocal * *world2D;
        world3D = ToMatrix4d(*world2D);
      } else {
        world3D = ToMatrix4d(parentFromLocal) * current.parentWorld3D;
      }
    } else if (const Transform3D* local3D = registry_->try_get<Transform3D>(entity)) {
      world2D.reset();
      world3D = local3D->parentFromLocal() * current.parentWorld3D;
    }

    if (world2D.has_value()) {
      registry_->emplace_or_replace<WorldTransform2D>(entity, WorldTransform2D{*world2D});
    } else {
      registry_->remove<WorldTransform2D>(entity);
    }
    registry_->emplace_or_replace<WorldTransform3D>(entity, WorldTransform3D{world3D});

    const std::vector<Entity>& kids = registry_->get<EntityInfo>(entity).children;
    for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
      pending.push_back({*it, world2D, world3D});
    }
  }
}

std::optional<Transform2d> World::worldFromLocal2D(Entity entity) const {
  if (!valid(entity)) {
    return std::nullopt;
  }
  if (const WorldTransform2D* world = registry_->try_get<WorldTransform2D>(entity)) {
    return world->worldFromLocal;
  }
  return std::nullopt;
}

std::optional<Matrix4d> World::worldFromLocal3D(Entity entity) const {
  if (!valid(entity)) {
    return std::nullopt;
  }
  if (const WorldTransform3D* world = registry_->try_get<WorldTransform3D>(entity)) {
    return world->worldFromLocal;
  }
  return std::nullopt;
}

void World::setComponentHasher(std::string name, ComponentHasher hasher) {
  for (auto& [existingName, existing] : hashers_) {
    if (existingName == name) {
      existing = std::move(hasher);
      return;
    }
  }
  hashers_.emplace_back(std::move(name), std::move(hasher));
  std::sort(hashers_.begin(), hashers_.end(),
            [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
}

uint64_t World::stateHash() const {
  StateHasher hasher;
  hasher.add(byId_.size());
  for (const auto& [id, entity] : byId_) {
    const EntityInfo& info = registry_->get<EntityInfo>(entity);
    hasher.add(id);
    hasher.addString(info.name);
    hasher.add(info.parent == entt::null ? 0 : registry_->get<EntityInfo>(info.parent).id);
    if (const Transform2D* t = registry_->try_get<Transform2D>(entity)) {
      hasher.addBool(true);
      HashTransform2D(*t, hasher);
    } else {
      hasher.addBool(false);
    }
    if (const Transform3D* t = registry_->try_get<Transform3D>(entity)) {
      hasher.addBool(true);
      HashTransform3D(*t, hasher);
    } else {
      hasher.addBool(false);
    }
    for (const auto& [name, hash] : hashers_) {
      hasher.addString(name);
      hash(*registry_, entity, hasher);
    }
  }
  return hasher.value();
}

}  // namespace donner::engine
