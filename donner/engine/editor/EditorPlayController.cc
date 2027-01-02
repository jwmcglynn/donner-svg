#include "donner/engine/editor/EditorPlayController.h"

#include <chrono>
#include <cstdio>
#include <unordered_map>

#include "donner/engine/editor/EditorSceneSerializer.h"

namespace donner::engine {

EditorPlayController::EditorPlayController(GameLoopOptions loopOptions)
    : loopOptions_(loopOptions), loop_(loopOptions) {}

void EditorPlayController::setGameModule(std::shared_ptr<GameModule> module, EditorModel& model) {
  module_ = std::move(module);
  if (module_ != nullptr) {
    module_->registerComponents(model.components());
    model.logInfo("PlayMode", "Registered game module '" + std::string(module_->name()) + "'");
  }
}

EditorStatus EditorPlayController::instantiateWorldFromScene(const EditorScene& scene) {
  auto nextWorld = std::make_unique<World>();

  std::unordered_map<uint64_t, Entity> created;
  created.reserve(scene.entities.size());

  // INVARIANT: Create parents before children so World::createWithId resolves parent links.
  size_t remaining = scene.entities.size();
  size_t guard = 0;
  while (remaining > 0 && guard <= scene.entities.size()) {
    ++guard;
    size_t progress = 0;
    for (const EditorSceneEntity& ent : scene.entities) {
      if (created.count(ent.id.value) > 0) {
        continue;
      }
      std::optional<Entity> parentEntity;
      if (ent.parent.has_value()) {
        const auto pit = created.find(ent.parent->value);
        if (pit == created.end()) {
          continue;
        }
        parentEntity = pit->second;
      }
      const auto maybeEntity = nextWorld->createWithId(ent.id, ent.name, parentEntity);
      if (!maybeEntity.has_value()) {
        return Unexpected(
            EditorError{EditorErrorCode::InvalidState,
                        "Failed to instantiate entity #" + std::to_string(ent.id.value)});
      }
      const Entity worldEnt = *maybeEntity;
      if (ent.transform2d.has_value()) {
        nextWorld->registry().emplace<Transform2D>(worldEnt, *ent.transform2d);
      }
      if (ent.transform3d.has_value()) {
        nextWorld->registry().emplace<Transform3D>(worldEnt, *ent.transform3d);
      }
      if (!ent.components.empty()) {
        nextWorld->registry().emplace<RuntimeSceneComponents>(
            worldEnt, RuntimeSceneComponents{ent.components});
      }
      created[ent.id.value] = worldEnt;
      ++progress;
      --remaining;
    }
    if (progress == 0 && remaining > 0) {
      return Unexpected(
          EditorError{EditorErrorCode::CycleDetected, "Unresolvable parent hierarchy in scene"});
    }
  }

  nextWorld->updateTransforms();
  world_ = std::move(nextWorld);
  return {};
}

void EditorPlayController::syncLiveSceneFromWorld() {
  if (world_ == nullptr) {
    return;
  }
  liveScene_.entities.clear();
  const std::vector<Entity> entities = world_->entitiesById();
  liveScene_.entities.reserve(entities.size());

  for (Entity ent : entities) {
    EditorSceneEntity out;
    out.id = world_->id(ent);
    out.name = world_->name(ent);
    if (const auto parentEnt = world_->parent(ent)) {
      out.parent = world_->id(*parentEnt);
    }
    if (const auto* t2 = world_->registry().try_get<Transform2D>(ent)) {
      out.transform2d = *t2;
    }
    if (const auto* t3 = world_->registry().try_get<Transform3D>(ent)) {
      out.transform3d = *t3;
    }
    if (const auto* comps = world_->registry().try_get<RuntimeSceneComponents>(ent)) {
      out.components = comps->components;
    }
    liveScene_.entities.push_back(std::move(out));
  }
}

EditorStatus EditorPlayController::start(EditorModel& model, uint64_t seed) {
  if (active()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "Play mode is already active"});
  }
  const auto startClock = std::chrono::steady_clock::now();

  auto canonical = SaveEditorSceneJson(model.scene());
  if (!canonical.has_value()) {
    return Unexpected(std::move(canonical).error());
  }

  prePlayCanonicalJson_ = std::move(*canonical);
  prePlaySnapshot_ = model.scene();
  prePlaySelection_ = model.selection();
  liveScene_ = prePlaySnapshot_;
  keptChanges_.clear();

  if (EditorStatus status = instantiateWorldFromScene(prePlaySnapshot_); !status.has_value()) {
    return status;
  }

  scheduler_ = SystemScheduler{};
  loop_ = GameLoop(loopOptions_);
  rng_ = Rng(seed);
  inputState_ = InputState{};

  if (module_ != nullptr) {
    module_->createSystems(scheduler_);
    scheduler_.attach(*world_);
    module_->start(*world_, liveScene_);
    world_->updateTransforms();
  }
  syncLiveSceneFromWorld();
  state_ = EditorPlayModeState::Playing;

  const auto endClock = std::chrono::steady_clock::now();
  lastStartDurationMs_ = std::chrono::duration<double, std::milli>(endClock - startClock).count();

  char msBuf[32];
  std::snprintf(msBuf, sizeof(msBuf), "%.1f ms", lastStartDurationMs_);
  model.logInfo("PlayMode", std::string("Started play mode in ") + msBuf);
  return {};
}

void EditorPlayController::pause() {
  if (state_ == EditorPlayModeState::Playing) {
    state_ = EditorPlayModeState::Paused;
    loop_.setPaused(true);
  }
}

void EditorPlayController::resume() {
  if (state_ == EditorPlayModeState::Paused) {
    state_ = EditorPlayModeState::Playing;
    loop_.setPaused(false);
  }
}

void EditorPlayController::togglePause() {
  if (state_ == EditorPlayModeState::Playing) {
    pause();
  } else if (state_ == EditorPlayModeState::Paused) {
    resume();
  }
}

void EditorPlayController::runFixedStep(uint64_t stepIndex, const ActionFrame& frame) {
  inputState_.update(frame);
  StepContext ctx;
  ctx.stepIndex = stepIndex;
  ctx.stepSeconds = loop_.stepSeconds();
  ctx.input = &inputState_;
  ctx.rng = &rng_;

  scheduler_.step(*world_, ctx);
  if (module_ != nullptr) {
    module_->step(*world_, ctx);
  }
  world_->updateTransforms();
}

FrameTiming EditorPlayController::advance(double elapsedSeconds) {
  if (state_ != EditorPlayModeState::Playing || world_ == nullptr) {
    return {};
  }
  const FrameTiming timing = loop_.advance(elapsedSeconds);
  for (int i = 0; i < timing.steps; ++i) {
    const ActionFrame frame = inputMap_.sample();
    runFixedStep(timing.firstStep + static_cast<uint64_t>(i), frame);
  }
  if (timing.steps > 0) {
    syncLiveSceneFromWorld();
  }
  return timing;
}

bool EditorPlayController::stepOnce(const std::optional<ActionFrame>& explicitFrame) {
  if (!active() || world_ == nullptr) {
    return false;
  }
  const bool wasPaused = loop_.paused();
  if (!wasPaused) {
    pause();
  }
  loop_.singleStep();
  const FrameTiming timing = loop_.advance(loop_.stepSeconds());
  if (timing.steps <= 0) {
    return false;
  }
  const ActionFrame frame = explicitFrame.has_value() ? *explicitFrame : inputMap_.sample();
  runFixedStep(timing.firstStep, frame);
  syncLiveSceneFromWorld();
  return true;
}

void EditorPlayController::draw(ISceneViewport& viewport) const {
  if (active() && world_ != nullptr && module_ != nullptr) {
    module_->draw(*world_, viewport);
  }
}

void EditorPlayController::upsertKeptChange(KeptChange change) {
  for (KeptChange& existing : keptChanges_) {
    if (existing.kind == change.kind && existing.entityId == change.entityId &&
        existing.componentName == change.componentName &&
        existing.propertyName == change.propertyName) {
      existing = std::move(change);
      return;
    }
  }
  keptChanges_.push_back(std::move(change));
}

EditorStatus EditorPlayController::keepTransform3D(EditorModel& model, StableId entityId) {
  if (!active() || world_ == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "Not in play mode"});
  }
  if (prePlaySnapshot_.find(entityId) == nullptr) {
    return Unexpected(
        EditorError{EditorErrorCode::NotFound, "Entity does not exist in authored scene"});
  }
  const auto worldEnt = world_->find(entityId);
  if (!worldEnt.has_value()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing in live play world"});
  }
  const auto* t3 = world_->registry().try_get<Transform3D>(*worldEnt);
  if (t3 == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity has no live Transform3D"});
  }
  KeptChange change;
  change.kind = KeptChange::Kind::Transform3D;
  change.entityId = entityId;
  change.transform3d = *t3;
  upsertKeptChange(std::move(change));
  model.logInfo("PlayMode",
                "Marked Transform3D on #" + std::to_string(entityId.value) + " to keep after stop");
  return {};
}

EditorStatus EditorPlayController::keepTransform2D(EditorModel& model, StableId entityId) {
  if (!active() || world_ == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "Not in play mode"});
  }
  if (prePlaySnapshot_.find(entityId) == nullptr) {
    return Unexpected(
        EditorError{EditorErrorCode::NotFound, "Entity does not exist in authored scene"});
  }
  const auto worldEnt = world_->find(entityId);
  if (!worldEnt.has_value()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing in live play world"});
  }
  const auto* t2 = world_->registry().try_get<Transform2D>(*worldEnt);
  if (t2 == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity has no live Transform2D"});
  }
  KeptChange change;
  change.kind = KeptChange::Kind::Transform2D;
  change.entityId = entityId;
  change.transform2d = *t2;
  upsertKeptChange(std::move(change));
  return {};
}

EditorStatus EditorPlayController::keepComponentProperty(EditorModel& model, StableId entityId,
                                                         std::string_view componentName,
                                                         std::string_view propertyName) {
  if (!active() || world_ == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "Not in play mode"});
  }
  if (prePlaySnapshot_.find(entityId) == nullptr) {
    return Unexpected(
        EditorError{EditorErrorCode::NotFound, "Entity does not exist in authored scene"});
  }
  const auto worldEnt = world_->find(entityId);
  if (!worldEnt.has_value()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing in live play world"});
  }
  const auto* comps = world_->registry().try_get<RuntimeSceneComponents>(*worldEnt);
  if (comps == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity has no live components"});
  }
  const auto compIt = comps->components.find(std::string(componentName));
  if (compIt == comps->components.end()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Live component not found"});
  }
  const auto propIt = compIt->second.find(std::string(propertyName));
  if (propIt == compIt->second.end()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Live property not found"});
  }

  KeptChange change;
  change.kind = KeptChange::Kind::ComponentProperty;
  change.entityId = entityId;
  change.componentName = std::string(componentName);
  change.propertyName = std::string(propertyName);
  change.propertyValue = propIt->second;
  upsertKeptChange(std::move(change));
  model.logInfo("PlayMode", "Marked " + std::string(componentName) + "." +
                                std::string(propertyName) + " to keep after stop");
  return {};
}

EditorStatus EditorPlayController::keepEntityName(EditorModel& model, StableId entityId) {
  if (!active() || world_ == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "Not in play mode"});
  }
  if (prePlaySnapshot_.find(entityId) == nullptr) {
    return Unexpected(
        EditorError{EditorErrorCode::NotFound, "Entity does not exist in authored scene"});
  }
  const auto worldEnt = world_->find(entityId);
  if (!worldEnt.has_value()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing in live play world"});
  }
  KeptChange change;
  change.kind = KeptChange::Kind::Name;
  change.entityId = entityId;
  change.name = world_->name(*worldEnt);
  upsertKeptChange(std::move(change));
  return {};
}

EditorStatus EditorPlayController::stop(EditorModel& model) {
  if (!active()) {
    return {};
  }
  if (module_ != nullptr && world_ != nullptr) {
    module_->stop(*world_);
  }
  world_.reset();
  scheduler_ = SystemScheduler{};
  state_ = EditorPlayModeState::Editing;

  model.mutableSceneForCommand() = prePlaySnapshot_;
  model.setSelection(prePlaySelection_);

  if (!keptChanges_.empty()) {
    std::vector<std::unique_ptr<IEditorCommand>> batch;
    batch.reserve(keptChanges_.size());
    for (const KeptChange& change : keptChanges_) {
      switch (change.kind) {
        case KeptChange::Kind::Name:
          batch.push_back(std::make_unique<RenameEntityCommand>(change.entityId, change.name));
          break;
        case KeptChange::Kind::Transform2D:
          batch.push_back(
              std::make_unique<SetTransform2DCommand>(change.entityId, change.transform2d));
          break;
        case KeptChange::Kind::Transform3D:
          batch.push_back(
              std::make_unique<SetTransform3DCommand>(change.entityId, change.transform3d));
          break;
        case KeptChange::Kind::ComponentProperty:
          batch.push_back(std::make_unique<SetComponentValueCommand>(
              change.entityId, change.componentName, change.propertyName, change.propertyValue));
          break;
      }
    }
    const size_t keptCount = batch.size();
    keptChanges_.clear();
    if (EditorStatus status = model.executeCommand(
            std::make_unique<CompositeEditorCommand>("Keep Play Mode Changes", std::move(batch)));
        !status.has_value()) {
      return status;
    }
    model.logInfo("PlayMode",
                  "Stopped play mode and applied " + std::to_string(keptCount) + " kept change(s)");
  } else {
    model.logInfo("PlayMode", "Stopped play mode (scene restored)");
  }

  return {};
}

InspectorPlayBridge EditorPlayController::buildInspectorBridge(EditorModel& model) {
  InspectorPlayBridge bridge;
  bridge.active = active();
  if (!bridge.active) {
    return bridge;
  }
  if (const auto selId = model.primarySelection()) {
    bridge.liveEntity = liveScene_.find(*selId);
  }
  bridge.onKeepTransform3D = [this, &model](StableId entityId) {
    (void)keepTransform3D(model, entityId);
  };
  bridge.onKeepComponentProperty = [this, &model](StableId entityId, std::string_view comp,
                                                  std::string_view prop) {
    (void)keepComponentProperty(model, entityId, comp, prop);
  };
  return bridge;
}

}  // namespace donner::engine
