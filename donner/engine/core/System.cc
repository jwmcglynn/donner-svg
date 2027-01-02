#include "donner/engine/core/System.h"

#include <algorithm>

namespace donner::engine {

bool SystemScheduler::add(std::unique_ptr<System> system, int order) {
  if (system == nullptr || systems_.size() >= kMaxSystems || find(system->name()) != nullptr) {
    return false;
  }
  Entry entry{order, nextSequence_++, std::move(system)};
  const auto position =
      std::upper_bound(systems_.begin(), systems_.end(), entry, [](const Entry& a, const Entry& b) {
        return a.order != b.order ? a.order < b.order : a.sequence < b.sequence;
      });
  systems_.insert(position, std::move(entry));
  return true;
}

bool SystemScheduler::remove(std::string_view name) {
  const auto it = std::find_if(systems_.begin(), systems_.end(),
                               [name](const Entry& entry) { return entry.system->name() == name; });
  if (it == systems_.end()) {
    return false;
  }
  systems_.erase(it);
  return true;
}

System* SystemScheduler::find(std::string_view name) const {
  for (const Entry& entry : systems_) {
    if (entry.system->name() == name) {
      return entry.system.get();
    }
  }
  return nullptr;
}

std::vector<std::string> SystemScheduler::runOrder() const {
  std::vector<std::string> names;
  names.reserve(systems_.size());
  for (const Entry& entry : systems_) {
    names.emplace_back(entry.system->name());
  }
  return names;
}

void SystemScheduler::attach(World& world) {
  for (Entry& entry : systems_) {
    entry.system->attach(world);
  }
}

void SystemScheduler::step(World& world, const StepContext& context) {
  for (Entry& entry : systems_) {
    entry.system->step(world, context);
  }
}

}  // namespace donner::engine
