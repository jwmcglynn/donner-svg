#include "donner/script/DomBindings.h"

#include <optional>
#include <tuple>
#include <utility>

#include "donner/script/DomFunctions.h"
#include "donner/script/DomObjects.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

DomBindings::DomBindings(std::unique_ptr<DomObjects> objects) : objects_(std::move(objects)) {}

DomBindings::~DomBindings() = default;

std::unique_ptr<DomBindings> DomBindings::Create(const svg::SVGDocument& document,
                                                 ScriptOptions options,
                                                 std::function<void(const ScriptError&)> onError) {
  std::unique_ptr<DomBindings> bindings(
      new DomBindings(std::make_unique<DomObjects>(document)));  // NOLINT: Private constructor.
  DomObjects& objects = *bindings->objects_;
  objects.setErrorHandler(std::move(onError));
  options.onEnd = [&objects, onEnd = std::move(options.onEnd)] {
    objects.releaseAll();
    if (onEnd) {
      onEnd();
    }
  };
  bindings->engine_ = ScriptEngine::Create(std::move(options));
  if (bindings->engine_ == nullptr) {
    return nullptr;
  }
  ScriptEngine& engine = *bindings->engine_;
  const std::optional<ScriptError> error = engine.call([&](JSContext* context) {
    return objects.start(context, engine) && AddDomFunctions(context);
  });
  return error ? nullptr : std::move(bindings);
}

void DomBindings::collectRemovedElements() {
  std::ignore = engine_->call([this](JSContext* context) {
    if (const std::optional<svg::SVGDocument> document = objects_->document()) {
      objects_->collect(context, *document);
    }
    return true;
  });
}

std::size_t DomBindings::elementObjectCount() const {
  std::size_t count = 0;
  std::ignore = engine_->call([this, &count](JSContext*) {
    count = objects_->size();
    return true;
  });
  return count;
}

}  // namespace donner::script
