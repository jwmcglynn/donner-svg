#pragma once
/// @file

#include <optional>
#include <utility>

#include "donner/base/EcsRegistry.h"

namespace donner::svg::components {

/// Exchanges a registry context object with a held one, and exchanges them back at the end of the
/// scope. Either may be missing.
template <typename T>
class ScopedContextSwap {
public:
  /**
   * Install the held object.
   *
   * @param registry Registry whose context changes.
   * @param held Object to install. Holds the object of the registry until the end of the scope.
   */
  ScopedContextSwap(Registry& registry, std::optional<T>& held) : registry_(registry), held_(held) {
    swap();
  }

  ~ScopedContextSwap() { swap(); }

  ScopedContextSwap(const ScopedContextSwap&) = delete;
  ScopedContextSwap& operator=(const ScopedContextSwap&) = delete;

private:
  void swap() {
    std::optional<T> installed;
    if (T* existing = registry_.ctx().template find<T>()) {
      installed.emplace(std::move(*existing));
      registry_.ctx().template erase<T>();
    }
    if (held_) {
      registry_.ctx().template emplace<T>(std::move(*held_));
      held_.reset();
    }
    if (installed) {
      held_.emplace(std::move(*installed));
    }
  }

  Registry& registry_;
  std::optional<T>& held_;
};

}  // namespace donner::svg::components
