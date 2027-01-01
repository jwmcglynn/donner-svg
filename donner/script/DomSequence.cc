#include "donner/script/DomSequence.h"

#include <utility>

#include "donner/script/DomObjects.h"

namespace donner::script {

SequenceReader::~SequenceReader() {
  JS_FreeValue(context_, value_);
  JS_FreeValue(context_, nextFunction_);
  JS_FreeValue(context_, iterator_);
}

bool SequenceReader::start(JSValueConst sequence) {
  if (!JS_IsObject(sequence)) {
    JS_ThrowTypeError(context_, "The value is not a sequence");
    return false;
  }
  const JSAtom name = JS_ValueToAtom(context_, DomObjects::Of(context_).iteratorSymbol());
  const JSValue method = JS_GetProperty(context_, sequence, name);
  JS_FreeAtom(context_, name);
  if (JS_IsException(method)) {
    return false;
  }
  // SPEC: Web IDL, sequence<T>: an object without an iterator is an error. This throws for it,
  // because `undefined` is not a function.
  iterator_ = JS_Call(context_, method, sequence, 0, nullptr);
  JS_FreeValue(context_, method);
  if (JS_IsException(iterator_)) {
    return false;
  }
  if (!JS_IsObject(iterator_)) {
    JS_ThrowTypeError(context_, "The iterator is not an object");
    return false;
  }
  nextFunction_ = JS_GetPropertyStr(context_, iterator_, "next");
  return !JS_IsException(nextFunction_);
}

SequenceReader::Step SequenceReader::next() {
  JS_FreeValue(context_, std::exchange(value_, JS_UNDEFINED));
  const JSValue result = JS_Call(context_, nextFunction_, iterator_, 0, nullptr);
  if (JS_IsException(result)) {
    return Step::Failed;
  }
  const Step step = readResult(result);
  JS_FreeValue(context_, result);
  return step;
}

SequenceReader::Step SequenceReader::readResult(JSValueConst result) {
  if (!JS_IsObject(result)) {
    JS_ThrowTypeError(context_, "The result of the iterator is not an object");
    return Step::Failed;
  }
  const JSValue done = JS_GetPropertyStr(context_, result, "done");
  if (JS_IsException(done)) {
    return Step::Failed;
  }
  const bool isDone = JS_ToBool(context_, done) != 0;
  JS_FreeValue(context_, done);
  if (isDone) {
    return Step::Done;
  }
  value_ = JS_GetPropertyStr(context_, result, "value");
  return JS_IsException(value_) ? Step::Failed : Step::Value;
}

}  // namespace donner::script
