#pragma once
/// @file

#include <optional>
#include <string_view>
#include <vector>

#include "donner/base/ParseDiagnostic.h"

namespace donner::svg {

class DomEvent;

/**
 * Runs the scripts of one document, which owns it. Implemented by
 * `donner::script::DocumentScripts`, so that documents work without a script engine.
 */
class DocumentScriptHost {
public:
  /// Destructor. The document may already be unavailable.
  virtual ~DocumentScriptHost() = default;

  /**
   * Run the text of an event attribute, such as `onclick`. The thread has no access to the
   * document.
   *
   * @param event Event that is being sent to the element with the attribute.
   * @param code Value of the attribute.
   */
  virtual void runEventAttribute(DomEvent& event, std::string_view code) = 0;

  /**
   * Run the functions that waited for a time.
   *
   * @param seconds Time of the document.
   */
  virtual void setTime(double seconds) = 0;

  /// Return the time for which the next function waits, in seconds. Empty if none waits. The thread
  /// has no access to the document.
  virtual std::optional<double> nextTime() = 0;

  /// Return the errors since the last call, oldest first.
  virtual std::vector<ParseDiagnostic> takeDiagnostics() = 0;
};

}  // namespace donner::svg
