#pragma once
/// @file

#include <cstdint>
#include <ostream>

#include "donner/base/FileOffset.h"
#include "donner/base/RcString.h"

namespace donner {

/// Severity level for a parser diagnostic.
enum class DiagnosticSeverity : uint8_t {
  Warning,  ///< Non-fatal issue; parsing continues.
  Error,    ///< Fatal issue; parsing may stop or produce partial results.
};

/// Ostream output operator for \ref DiagnosticSeverity.
inline std::ostream& operator<<(std::ostream& os, DiagnosticSeverity severity) {
  switch (severity) {
    case DiagnosticSeverity::Warning: return os << "warning";
    case DiagnosticSeverity::Error: return os << "error";
  }
  return os << "unknown";
}

/// What a \ref ParseDiagnostic is about, for code that acts on it. The wording of
/// \ref ParseDiagnostic::reason may change, and it can contain names from the parsed text.
enum class DiagnosticKind : uint8_t {
  General,          ///< Anything that has no other kind.
  UnclosedSection,  ///< A comment, CDATA section or instruction has no end. Text behind it can
                    ///< complete it.
  UnclosedElement,  ///< The tags of an element do not match or are not complete. Text around it
                    ///< can complete them.
  SourceSizeLimit,  ///< The text is larger than the limit.
  EntityLimit,      ///< There are more entities or references to them than the limits allow.
  NodeLimit,        ///< The tree has more nodes than the limit.
  DepthLimit,       ///< The tree is deeper than the limit.
  AttributeLimit,   ///< An element or the tree has more attributes than the limit.
  ScriptError,      ///< A script failed or did not run. The other scripts of the document can still
                    ///< run.
  ScriptsStopped,   ///< A limit ended all scripts of the document.
  ScriptLowStack,   ///< The thread has too little free stack, which ended all scripts of the
                    ///< document.
};

/// Whether \p kind says that a text or a tree goes over a resource limit.
constexpr bool IsLimit(DiagnosticKind kind) {
  switch (kind) {
    case DiagnosticKind::SourceSizeLimit:
    case DiagnosticKind::EntityLimit:
    case DiagnosticKind::NodeLimit:
    case DiagnosticKind::DepthLimit:
    case DiagnosticKind::AttributeLimit: return true;
    default: return false;
  }
}

/// Whether \p kind says that no script of the document can run anymore.
constexpr bool StopsAllScripts(DiagnosticKind kind) {
  return kind == DiagnosticKind::ScriptsStopped || kind == DiagnosticKind::ScriptLowStack;
}

/**
 * A diagnostic message from a parser, with severity, source range, and human-readable reason.
 *
 * This is the shared diagnostic type used across all donner parsers (XML, SVG, CSS, etc.).
 */
struct ParseDiagnostic {
  /// Severity of this diagnostic.
  DiagnosticSeverity severity = DiagnosticSeverity::Error;

  /// Human-readable description of the problem.
  RcString reason;

  /// Source range that this diagnostic applies to. For point diagnostics where
  /// the end is unknown, start == end.
  SourceRange range = {FileOffset::Offset(0), FileOffset::Offset(0)};

  /// What this diagnostic is about.
  DiagnosticKind kind = DiagnosticKind::General;

  /// Create an error diagnostic at a single offset.
  static ParseDiagnostic Error(RcString reason, FileOffset location,
                               DiagnosticKind kind = DiagnosticKind::General) {
    return {DiagnosticSeverity::Error, std::move(reason), {location, location}, kind};
  }

  /// Create an error diagnostic with a source range.
  static ParseDiagnostic Error(RcString reason, SourceRange range,
                               DiagnosticKind kind = DiagnosticKind::General) {
    return {DiagnosticSeverity::Error, std::move(reason), range, kind};
  }

  /// Create a warning diagnostic at a single offset.
  static ParseDiagnostic Warning(RcString reason, FileOffset location,
                                 DiagnosticKind kind = DiagnosticKind::General) {
    return {DiagnosticSeverity::Warning, std::move(reason), {location, location}, kind};
  }

  /// Create a warning diagnostic with a source range.
  static ParseDiagnostic Warning(RcString reason, SourceRange range,
                                 DiagnosticKind kind = DiagnosticKind::General) {
    return {DiagnosticSeverity::Warning, std::move(reason), range, kind};
  }

  /// Equality operator.
  bool operator==(const ParseDiagnostic& other) const = default;

  /// Ostream output operator for \ref ParseDiagnostic, outputs severity and error message.
  friend std::ostream& operator<<(std::ostream& os, const ParseDiagnostic& diag);
};

}  // namespace donner
