#pragma once
/// @file

#include <cstdint>

#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Reads an argument that Web IDL calls a `sequence`: an array, or any other object with an
 * iterator.
 *
 * The iterator can run a function of the script, which can do everything that a script can do. It
 * can also have no end. The engine checks the time limit, because each value is a call, but a
 * caller that keeps the values has to count their memory.
 */
class SequenceReader {
public:
  /// Result of \ref next.
  enum class Step : std::uint8_t {
    Value,   ///< There is a \ref value.
    Done,    ///< The sequence is at its end.
    Failed,  ///< There is an exception, or the script reached a limit.
  };

  /// Constructor.
  explicit SequenceReader(JSContext* context) : context_(context) {}

  /// Destructor.
  ~SequenceReader();

  SequenceReader(const SequenceReader&) = delete;
  SequenceReader& operator=(const SequenceReader&) = delete;

  /**
   * Get the iterator. Call this once, before \ref next.
   *
   * @param sequence The argument, which has to stay alive.
   * @return False after an exception, such as the one for a value without an iterator.
   */
  bool start(JSValueConst sequence);

  /// Get the next value.
  Step next();

  /// The value that \ref next found. It is valid until the next call.
  JSValueConst value() const { return value_; }

private:
  /// Get `done` and `value` from what the iterator returned.
  Step readResult(JSValueConst result);

  JSContext* context_;
  JSValue iterator_ = JS_UNDEFINED;
  JSValue nextFunction_ = JS_UNDEFINED;
  JSValue value_ = JS_UNDEFINED;
};

}  // namespace donner::script
