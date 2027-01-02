#include "donner/engine/core/PlaySession.h"

#include <format>
#include <utility>

#include "donner/base/ParseDiagnostic.h"

namespace donner::engine {
namespace {

ParseDiagnostic PlayError(std::string_view message) {
  return ParseDiagnostic::Error(RcString(message), FileOffset::Offset(0));
}

}  // namespace

std::ostream& operator<<(std::ostream& os, PlayState state) {
  switch (state) {
    case PlayState::Stopped: return os << "Stopped";
    case PlayState::Running: return os << "Running";
    case PlayState::Paused: return os << "Paused";
  }
  return os << "Unknown";
}

PlaySession::PlaySession(Scene& authoredScene, PlaySessionOptions options)
    : authoredScene_(authoredScene),
      options_(std::move(options)),
      loop_(options_.loop),
      recording_(options_.actionNames) {}

ParseResult<bool> PlaySession::start(uint64_t seed) {
  // Clone authored scene (resolving prefabs if any exist).
  Scene playScene = authoredScene_;
  bool hasPrefabs = false;
  for (const SceneEntity& entity : playScene.entities) {
    if (entity.prefab.has_value()) {
      hasPrefabs = true;
      break;
    }
  }
  if (hasPrefabs) {
    ParseResult<Scene> resolved =
        ResolvePrefabs(playScene, options_.prefabResolver, options_.sceneLimits);
    if (resolved.hasError()) {
      return std::move(resolved.error());
    }
    playScene = std::move(resolved.result());
  }

  ParseResult<World> instantiated = InstantiateScene(playScene, options_.sceneLimits);
  if (instantiated.hasError()) {
    return std::move(instantiated.error());
  }

  world_ = std::make_unique<World>(std::move(instantiated.result()));
  loop_.reset();
  loop_.setPaused(false);
  rng_ = Rng(seed);
  inputState_ = InputState();
  recording_ = InputRecording(options_.actionNames);
  systems_.attach(*world_);
  state_ = PlayState::Running;
  return true;
}

void PlaySession::pause() {
  if (state_ == PlayState::Running) {
    loop_.setPaused(true);
    state_ = PlayState::Paused;
  }
}

void PlaySession::resume() {
  if (state_ == PlayState::Paused) {
    loop_.setPaused(false);
    state_ = PlayState::Running;
  }
}

void PlaySession::stop() {
  world_.reset();
  loop_.reset();
  loop_.setPaused(false);
  inputState_ = InputState();
  state_ = PlayState::Stopped;
}

void PlaySession::executeSingleStep(uint64_t stepIndex, const ActionFrame& frame) {
  recording_.append(frame);
  inputState_.update(frame);
  const StepContext context{
      .stepIndex = stepIndex,
      .stepSeconds = loop_.stepSeconds(),
      .input = &inputState_,
      .rng = &rng_,
  };
  systems_.step(*world_, context);
  world_->updateTransforms();
}

FrameTiming PlaySession::advance(double elapsedSeconds, InputMap& input) {
  if (state_ == PlayState::Stopped || world_ == nullptr) {
    return FrameTiming{};
  }
  const FrameTiming timing = loop_.advance(elapsedSeconds);
  for (int i = 0; i < timing.steps; ++i) {
    const ActionFrame frame = input.sample();
    executeSingleStep(timing.firstStep + static_cast<uint64_t>(i), frame);
  }
  return timing;
}

FrameTiming PlaySession::advance(double elapsedSeconds, const ActionFrame& frame) {
  if (state_ == PlayState::Stopped || world_ == nullptr) {
    return FrameTiming{};
  }
  const FrameTiming timing = loop_.advance(elapsedSeconds);
  for (int i = 0; i < timing.steps; ++i) {
    executeSingleStep(timing.firstStep + static_cast<uint64_t>(i), frame);
  }
  return timing;
}

bool PlaySession::stepOnce(const ActionFrame& frame) {
  if (state_ == PlayState::Stopped || world_ == nullptr) {
    return false;
  }
  if (state_ == PlayState::Paused) {
    loop_.singleStep();
    const FrameTiming timing = loop_.advance(0.0);
    if (timing.steps == 0) {
      return false;
    }
    executeSingleStep(timing.firstStep, frame);
    return true;
  }
  // When running, advance by exactly one step.
  const bool wasPaused = loop_.paused();
  loop_.setPaused(true);
  loop_.singleStep();
  const FrameTiming timing = loop_.advance(0.0);
  loop_.setPaused(wasPaused);
  if (timing.steps == 0) {
    return false;
  }
  executeSingleStep(timing.firstStep, frame);
  return true;
}

ParseResult<bool> PlaySession::keepChange(const KeepTarget& target) {
  if (!active() || world_ == nullptr) {
    return PlayError("cannot keep change when play session is stopped");
  }
  if (!target.entityId.isValid()) {
    return PlayError("cannot keep change for invalid stable entity id 0");
  }

  const std::optional<Entity> liveEntity = world_->find(target.entityId);
  if (!liveEntity.has_value()) {
    return PlayError(
        std::format("entity {} does not exist in live play world", target.entityId.value));
  }
  SceneEntity* authored = authoredScene_.find(target.entityId);
  if (authored == nullptr) {
    return PlayError(
        std::format("entity {} does not exist in authored scene", target.entityId.value));
  }

  switch (target.field) {
    case KeepField::Name: {
      const std::string& liveName = world_->name(*liveEntity);
      if (liveName.size() > options_.sceneLimits.maxNameLength) {
        return PlayError("live entity name exceeds scene limit");
      }
      if (authored->name == liveName) {
        return false;
      }
      authored->name = liveName;
      return true;
    }
    case KeepField::Transform2D: {
      const Transform2D* live = world_->registry().try_get<Transform2D>(*liveEntity);
      std::optional<Transform2D> next =
          live != nullptr ? std::optional<Transform2D>(*live) : std::nullopt;
      if (authored->transform2d == next) {
        return false;
      }
      authored->transform2d = next;
      return true;
    }
    case KeepField::Transform3D: {
      const Transform3D* live = world_->registry().try_get<Transform3D>(*liveEntity);
      std::optional<Transform3D> next =
          live != nullptr ? std::optional<Transform3D>(*live) : std::nullopt;
      if (authored->transform3d == next) {
        return false;
      }
      authored->transform3d = next;
      return true;
    }
    case KeepField::Component: {
      if (target.component.empty()) {
        return PlayError("component name must not be empty");
      }
      const SceneComponents* liveComps = world_->registry().try_get<SceneComponents>(*liveEntity);
      if (liveComps == nullptr || !liveComps->components.contains(target.component)) {
        if (authored->components.erase(target.component) > 0) {
          return true;
        }
        return PlayError(std::format("component '{}' not found on live entity {}", target.component,
                                     target.entityId.value));
      }
      const PropertyMap& liveProps = liveComps->components.at(target.component);
      if (const auto it = authored->components.find(target.component);
          it != authored->components.end() && it->second == liveProps) {
        return false;
      }
      authored->components[target.component] = liveProps;
      return true;
    }
    case KeepField::ComponentProperty: {
      if (target.component.empty() || target.property.empty()) {
        return PlayError("component and property names must not be empty");
      }
      const SceneComponents* liveComps = world_->registry().try_get<SceneComponents>(*liveEntity);
      if (liveComps == nullptr) {
        return PlayError(
            std::format("live entity {} has no scene components", target.entityId.value));
      }
      const auto compIt = liveComps->components.find(target.component);
      if (compIt == liveComps->components.end()) {
        return PlayError(std::format("component '{}' not found on live entity {}", target.component,
                                     target.entityId.value));
      }
      const auto propIt = compIt->second.find(target.property);
      if (propIt == compIt->second.end()) {
        return PlayError(std::format("property '{}.{}' not found on live entity {}",
                                     target.component, target.property, target.entityId.value));
      }
      PropertyMap& authoredProps = authored->components[target.component];
      if (const auto existing = authoredProps.find(target.property);
          existing != authoredProps.end() && existing->second == propIt->second) {
        return false;
      }
      authoredProps[target.property] = propIt->second;
      return true;
    }
  }
  return PlayError("unknown keep field");
}

ParseResult<bool> PlaySession::keepName(StableId entityId) {
  return keepChange(KeepTarget{.entityId = entityId, .field = KeepField::Name});
}

ParseResult<bool> PlaySession::keepTransform2D(StableId entityId) {
  return keepChange(KeepTarget{.entityId = entityId, .field = KeepField::Transform2D});
}

ParseResult<bool> PlaySession::keepTransform3D(StableId entityId) {
  return keepChange(KeepTarget{.entityId = entityId, .field = KeepField::Transform3D});
}

ParseResult<bool> PlaySession::keepComponent(StableId entityId, std::string_view component) {
  return keepChange(KeepTarget{
      .entityId = entityId,
      .field = KeepField::Component,
      .component = std::string(component),
  });
}

ParseResult<bool> PlaySession::keepComponentProperty(StableId entityId, std::string_view component,
                                                     std::string_view property) {
  return keepChange(KeepTarget{
      .entityId = entityId,
      .field = KeepField::ComponentProperty,
      .component = std::string(component),
      .property = std::string(property),
  });
}

uint64_t PlaySession::stateHash() const {
  if (!active() || world_ == nullptr) {
    return 0;
  }
  return world_->stateHash();
}

}  // namespace donner::engine
