#include "donner/script/DomObjects.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "donner/base/VectorUtils.h"
#include "donner/script/DomLists.h"
#include "donner/script/DomTokenList.h"

namespace donner::script {

namespace {

/// Memory use from which \ref DomObjects::wrap collects, for an engine with this memory limit.
std::size_t MinimumCollectBytes(std::size_t memoryLimit) {
  constexpr std::size_t kMinimumBytes = 4 * 1024 * 1024;
  return std::min(kMinimumBytes, memoryLimit / 2);
}

std::size_t MeasureNodes(const svg::SVGDocument& document) {
  return document.nodeCount();
}

/// What this much text counts in \ref ScriptLimits::textBytes.
std::size_t CountText(std::size_t bytes, std::size_t attributes) {
  return bytes + attributes * ScriptLimits::kAttributeBytes;
}

std::size_t MeasureText(const svg::SVGDocument& document) {
  const svg::SVGDocument::ContentSize size = document.contentSize();
  return CountText(size.bytes, size.attributes);
}

}  // namespace

DomObjects::DomObjects(const svg::SVGDocument& document)
    : document_(document.handle()),
      nodeQuota_(document, &MeasureNodes, ScriptErrorType::NodeLimit),
      textQuota_(document, &MeasureText, ScriptErrorType::WriteLimit) {
  elementPrototypes_.fill(JS_UNDEFINED);
}

DomObjects::~DomObjects() {
  *link_ = nullptr;
  releaseAll();
}

DomObjects& DomObjects::Of(JSContext* context) {
  return *static_cast<DomObjects*>(JS_GetContextOpaque(context));
}

bool DomObjects::start(JSContext* context, ScriptEngine& engine) {
  engine_ = &engine;
  nodeQuota_.limit = engine.limits().nodes;
  textQuota_.limit = engine.limits().textBytes;
  collectAtBytes_ = MinimumCollectBytes(engine.limits().memoryBytes);
  JS_SetContextOpaque(context, this);

  JSRuntime* const runtime = JS_GetRuntime(context);
  static constexpr JSClassDef kElementClass = {
      .class_name = "Element",
      .finalizer = &DomObjects::FinalizeElement,
      .gc_mark = &DomObjects::MarkElement,
  };
  struct ViewClass {
    const char* name;
    JSClassExoticMethods* properties = nullptr;
  };
  const std::array<ViewClass, kElementViewCount> views = {{
      {"DOMTokenList", &TokenListIndexes()},
      {"CSSStyleDeclaration"},
      {"SVGAnimatedString"},
      {"SVGAnimatedLength"},
      {"SVGLength"},
      {"SVGAnimatedLengthList"},
      {"SVGLengthList", &ListIndexes(ListItemKind::Length)},
      {"SVGAnimatedNumberList"},
      {"SVGNumberList", &ListIndexes(ListItemKind::Number)},
      {"SVGAnimatedNumber"},
      {"SVGAnimatedRect"},
      {"SVGRect"},
      {"DOMTokenList", &TokenListIndexes()},
  }};
  JS_NewClassID(runtime, &elementClass_);
  if (!events_.start(context) || !urls_.start(context) || !styleSheets_.start(context) ||
      !listItems_.start(context) || JS_NewClass(runtime, elementClass_, &kElementClass) != 0) {
    return false;
  }
  for (std::size_t i = 0; i < kElementViewCount; ++i) {
    const JSClassDef viewClass = {
        .class_name = views[i].name,
        .finalizer = &DomObjects::FinalizeView,
        .gc_mark = &DomObjects::MarkView,
        .exotic = views[i].properties,
    };
    JS_NewClassID(runtime, &viewClasses_[i]);
    if (JS_NewClass(runtime, viewClasses_[i], &viewClass) != 0) {
      return false;
    }
  }
  return true;
}

std::optional<svg::SVGDocument> DomObjects::document() const {
  svg::SVGDocumentHandle handle = document_.lock();
  if (!handle) {
    return std::nullopt;
  }
  return svg::SVGDocument::CreateFromHandle(std::move(handle));
}

void DomObjects::setGeometryPrototype(JSContext* context, GeometryInterface geometryInterface,
                                      JSValue prototype) {
  JSValue& slot = geometryPrototypes_[static_cast<std::size_t>(geometryInterface)];
  JS_FreeValue(context, std::exchange(slot, prototype));
}

void DomObjects::setViewPrototype(JSContext* context, ElementView view, JSValue prototype) {
  JS_SetClassProto(context, viewClasses_[static_cast<std::size_t>(view)], prototype);
}

JSValue DomObjects::wrap(JSContext* context, const svg::SVGElement& element) {
  if (const auto it = nodes_.find(element.entity()); it != nodes_.end()) {
    return JS_DupValue(context, it->second->object);
  }
  // INVARIANT: The engine ends after it has used more than its limit, so a list ends here as well.
  if (engine_->memoryUsed() > engine_->limits().memoryBytes) {
    return JS_ThrowOutOfMemory(context);
  }
  if (engine_->memoryUsed() >= collectAtBytes_) {
    collect(context, svg::SVGElement(element).ownerDocument());
    // INVARIANT: The next limit is below the memory limit, so that removed elements are freed
    // before it ends the engine.
    const std::size_t used = engine_->memoryUsed();
    const std::size_t limit = engine_->limits().memoryBytes;
    const std::size_t left = limit - std::min(used, limit);
    collectAtBytes_ = std::max(MinimumCollectBytes(limit), used + std::min(used, left / 2));
  }
  const JSValue object = JS_NewObjectProtoClass(
      context, elementPrototypes_[static_cast<std::size_t>(element.type())], elementClass_);
  if (JS_IsException(object)) {
    return object;
  }
  auto node = std::make_unique<Node>(element);
  node->object = object;
  JS_SetOpaque(object, node.get());
  nodes_.emplace(element.entity(), std::move(node));
  return JS_DupValue(context, object);
}

JSValue DomObjects::view(JSContext* context, JSValueConst elementObject, ElementView view,
                         std::size_t attribute) {
  Node& node = *static_cast<Node*>(JS_GetOpaque(elementObject, elementClass_));
  const auto it = std::ranges::find_if(node.views, [&](const std::unique_ptr<View>& other) {
    return other->kind == view && other->attribute == attribute;
  });
  if (it != node.views.end()) {
    return JS_DupValue(context, (*it)->object);
  }
  const JSValue object = JS_NewObjectClass(context, viewClasses_[static_cast<std::size_t>(view)]);
  if (JS_IsException(object)) {
    return object;
  }
  // INVARIANT: The view owns a reference to the object of the element, so the node exists as long
  // as the view.
  JS_DupValue(context, node.object);
  node.views.push_back(std::make_unique<View>(View{&node, view, attribute, object}));
  JS_SetOpaque(object, node.views.back().get());
  if (const ViewInitializer init = viewInitializers_[static_cast<std::size_t>(view)];
      init && !init(context, object)) {
    JS_SetOpaque(object, nullptr);
    node.views.pop_back();
    JS_FreeValue(context, node.object);
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  return JS_DupValue(context, object);
}

std::optional<svg::SVGElement> DomObjects::element(const svg::SVGDocument& document,
                                                   JSValueConst value) const {
  const auto* node = static_cast<const Node*>(JS_GetOpaque(value, elementClass_));
  return node != nullptr ? std::make_optional(node->element.get(document)) : std::nullopt;
}

std::optional<svg::SVGElement> DomObjects::viewElement(const svg::SVGDocument& document,
                                                       JSValueConst value, ElementView view) const {
  const auto* shown =
      static_cast<const View*>(JS_GetOpaque(value, viewClasses_[static_cast<std::size_t>(view)]));
  return shown != nullptr ? std::make_optional(shown->node->element.get(document)) : std::nullopt;
}

std::size_t DomObjects::viewAttribute(JSValueConst value, ElementView view) const {
  return static_cast<const View*>(JS_GetOpaque(value, viewClasses_[static_cast<std::size_t>(view)]))
      ->attribute;
}

ScriptList& DomObjects::list(JSValueConst value, ElementView view) const {
  auto* const shown =
      static_cast<View*>(JS_GetOpaque(value, viewClasses_[static_cast<std::size_t>(view)]));
  if (!shown->list) {
    shown->list = std::make_unique<ScriptList>(shown->attribute);
  }
  return *shown->list;
}

void DomObjects::synchronizeLists(JSContext* context, const svg::SVGElement& element) const {
  const auto it = nodes_.find(element.entity());
  if (it == nodes_.end()) {
    return;
  }
  for (const std::unique_ptr<View>& view : it->second->views) {
    if (view->list) {
      view->list->synchronize(context, element);
    }
  }
}

std::vector<ScriptListener>* DomObjects::listeners(JSContext* context, JSValueConst target) {
  if (isDocumentObject(context, target)) {
    return &documentListeners_;
  }
  auto* node = static_cast<Node*>(JS_GetOpaque(target, elementClass_));
  return node != nullptr ? &node->listeners : nullptr;
}

std::vector<ScriptListener>* DomObjects::listeners(Entity element) {
  if (element == entt::null) {
    return &documentListeners_;
  }
  const auto it = nodes_.find(element);
  return it != nodes_.end() ? &it->second->listeners : nullptr;
}

bool DomObjects::reserveListener(JSContext* context, const svg::SVGDocument& document) {
  const std::size_t limit = engine_->limits().listeners;
  if (listenerCount_ >= limit) {
    collect(context, document);
  }
  if (listenerCount_ < limit) {
    return true;
  }
  engine_->reachLimit(ScriptErrorType::ListenerLimit);
  return false;
}

void DomObjects::addListener(std::vector<ScriptListener>& listeners,
                             const ScriptListener& listener) {
  listeners.push_back(listener);
  ++listenerCount_;
}

void DomObjects::eraseListener(JSContext* context, std::vector<ScriptListener>& listeners,
                               std::vector<ScriptListener>::iterator listener) {
  const ScriptListener erased = *listener;
  listeners.erase(listener);
  // INVARIANT: No limit counts the memory of a list, so it must not stay as large as it once was.
  ReleaseSpareCapacity(listeners);
  --listenerCount_;
  JS_FreeValue(context, erased.type);
  JS_FreeValue(context, erased.callback);
}

void DomObjects::report(const std::optional<ScriptError>& error) const {
  // INVARIANT: For Stopped, another call reports the limit that was reached.
  if (error && error->type != ScriptErrorType::Stopped && onError_) {
    onError_(*error);
  }
}

bool DomObjects::reserve(JSContext* context, const svg::SVGDocument& document, Quota& quota,
                         std::size_t count) {
  const auto fits = [&] {
    const std::size_t added = quota.maximum - std::min(quota.maximum, quota.initial);
    return added <= quota.limit && count <= quota.limit - added;
  };
  if (!fits()) {
    quota.maximum = quota.measure(document);
  }
  if (!fits()) {
    collect(context, document);
    quota.maximum = quota.measure(document);
  }
  if (!fits()) {
    engine_->reachLimit(quota.error);
    return false;
  }
  quota.maximum += count;
  return true;
}

bool DomObjects::reserveNodes(JSContext* context, const svg::SVGDocument& document,
                              std::size_t count) {
  return reserve(context, document, nodeQuota_, count);
}

bool DomObjects::reserveText(JSContext* context, const svg::SVGDocument& document,
                             std::size_t bytes, std::size_t attributes) {
  return reserve(context, document, textQuota_, CountText(bytes, attributes));
}

bool DomObjects::reserveArgumentBytes(std::size_t bytes) {
  if (bytes > engine_->limits().memoryBytes - argumentBytes_) {
    engine_->reachLimit(ScriptErrorType::MemoryLimit);
    return false;
  }
  argumentBytes_ += bytes;
  return true;
}

DomObjects::RemovedTrees DomObjects::removedTrees(const svg::SVGDocument& document) const {
  std::vector<Node*> nodes;
  std::vector<const svg::SVGElementRef*> elements;
  for (const auto& [entity, node] : nodes_) {
    nodes.push_back(node.get());
    elements.push_back(&node->element);
  }
  RemovedTrees result;
  for (const std::vector<std::size_t>& indexes :
       svg::SVGElementRef::RemovedTreesKeptOnlyBy(document, elements)) {
    std::vector<Node*>& tree = result.emplace_back();
    for (const std::size_t index : indexes) {
      tree.push_back(nodes[index]);
    }
  }
  return result;
}

void DomObjects::OfferToEngine(JSContext* context, std::span<Node* const> tree) {
  for (std::size_t i = 0; i < tree.size(); ++i) {
    tree[i]->next = JS_DupValue(context, tree[(i + 1) % tree.size()]->object);
  }
  for (const Node* node : tree) {
    JS_FreeValue(context, node->object);
  }
}

void DomObjects::TakeBack(JSContext* context, std::span<Node* const> tree) {
  // INVARIANT: The ring frees all objects of a tree or none, so the first one stands for all.
  if (!tree.front()->isAlive) {
    return;
  }
  for (const Node* node : tree) {
    JS_DupValue(context, node->object);
  }
  for (Node* node : tree) {
    JS_FreeValue(context, std::exchange(node->next, JS_UNDEFINED));
  }
}

std::vector<svg::SVGElementRef> DomObjects::takeDeadNodes() {
  std::vector<svg::SVGElementRef> result;
  for (auto it = nodes_.begin(); it != nodes_.end();) {
    if (it->second->isAlive) {
      ++it;
    } else {
      listenerCount_ -= it->second->listeners.size();
      result.push_back(std::move(it->second->element));
      it = nodes_.erase(it);
    }
  }
  return result;
}

void DomObjects::collect(JSContext* context, const svg::SVGDocument& document) {
  events_.sweep(context);
  std::vector<svg::SVGElementRef> released;
  {
    // INVARIANT: Keep the access until the end. Another thread could otherwise take a reference to
    // an element of a tree after the references were counted.
    const svg::DocumentWriteAccess access = document.writeAccess();
    const RemovedTrees trees = removedTrees(document);
    for (const std::vector<Node*>& tree : trees) {
      OfferToEngine(context, tree);
    }
    JS_RunGC(JS_GetRuntime(context));
    for (const std::vector<Node*>& tree : trees) {
      TakeBack(context, tree);
    }
    released = takeDeadNodes();
  }
  for (svg::SVGElementRef& element : released) {
    element.release(document);
  }
}

void DomObjects::releaseAll() {
  std::optional<svg::SVGDocument> currentDocument = document();
  const auto nodes = std::exchange(nodes_, {});
  const auto documentListeners = std::exchange(documentListeners_, {});
  listenerCount_ = 0;
  events_.releaseAll();
  listItems_.releaseAll();
  timers_.releaseAll();
  if (!currentDocument) {
    return;
  }
  for (const ScriptListener& listener : documentListeners) {
    currentDocument->removeEventListener(listener.handle);
  }
  for (const auto& [entity, node] : nodes) {
    for (const ScriptListener& listener : node->listeners) {
      node->element.get(*currentDocument).removeEventListener(listener.handle);
    }
    node->element.release(*currentDocument);
  }
}

void DomObjects::FinalizeElement(JSRuntime* runtime, JSValueConst value) {
  JSClassID classId = 0;
  if (auto* node = static_cast<Node*>(JS_GetAnyOpaque(value, &classId))) {
    node->isAlive = false;
    for (const std::unique_ptr<View>& view : node->views) {
      JS_FreeValueRT(runtime, std::exchange(view->object, JS_UNDEFINED));
    }
    for (const ScriptListener& listener : node->listeners) {
      JS_FreeValueRT(runtime, listener.type);
      JS_FreeValueRT(runtime, listener.callback);
    }
    JS_FreeValueRT(runtime, std::exchange(node->styleSheet, JS_UNDEFINED));
    JS_FreeValueRT(runtime, std::exchange(node->next, JS_UNDEFINED));
  }
}

void DomObjects::MarkElement(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark) {
  JSClassID classId = 0;
  if (const auto* node = static_cast<const Node*>(JS_GetAnyOpaque(value, &classId))) {
    for (const std::unique_ptr<View>& view : node->views) {
      JS_MarkValue(runtime, view->object, mark);
    }
    for (const ScriptListener& listener : node->listeners) {
      JS_MarkValue(runtime, listener.type, mark);
      JS_MarkValue(runtime, listener.callback, mark);
    }
    JS_MarkValue(runtime, node->styleSheet, mark);
    JS_MarkValue(runtime, node->next, mark);
  }
}

void DomObjects::FinalizeView(JSRuntime* runtime, JSValueConst value) {
  JSClassID classId = 0;
  if (const auto* view = static_cast<const View*>(JS_GetAnyOpaque(value, &classId))) {
    if (view->list) {
      view->list->finalize(runtime);
    }
    JS_FreeValueRT(runtime, view->node->object);
  }
}

void DomObjects::MarkView(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark) {
  JSClassID classId = 0;
  if (const auto* view = static_cast<const View*>(JS_GetAnyOpaque(value, &classId))) {
    JS_MarkValue(runtime, view->node->object, mark);
    if (view->list) {
      view->list->mark(runtime, mark);
    }
  }
}

}  // namespace donner::script
