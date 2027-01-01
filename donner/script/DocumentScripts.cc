#include "donner/script/DocumentScripts.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/Mutex.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/RcString.h"
#include "donner/base/StringUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/script/DomBindings.h"
#include "donner/svg/DocumentScriptHost.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/SVGScriptElement.h"

namespace donner::script {

namespace {

/// Location of errors that do not belong to a position in the source.
SourceRange NoLocation() {
  return {FileOffset::Offset(0), FileOffset::Offset(0)};
}

/// A `<script>` element, read before the first script runs and can change it.
struct ElementScript {
  std::string code;                     ///< Empty if it does not run.
  int line = 1;                         ///< Line of the source where \ref code starts.
  SourceRange location = NoLocation();  ///< Position of the element in the source.
  /// Why it does not run, if it does not. Empty if this is no error, because it contains data.
  std::optional<std::string_view> notSupported;
};

/// Whether a `type` attribute has a value that is not empty. White space around it and upper case
/// do not matter.
bool IsType(std::string_view type, std::string_view value) {
  return StringUtils::EqualsLowercase(StringUtils::TrimWhitespace(type), value);
}

/// Whether a `type` attribute stands for JavaScript that is not a module.
bool IsJavaScript(std::string_view type) {
  // SPEC: MIME Sniffing, section 4.6 (JavaScript MIME type). HTML, section 4.12.1: no type stands
  // for JavaScript.
  static constexpr std::array kTypes = std::to_array<std::string_view>(
      {"text/javascript", "application/javascript", "application/ecmascript",
       "application/x-ecmascript", "application/x-javascript", "text/ecmascript",
       "text/javascript1.0", "text/javascript1.1", "text/javascript1.2", "text/javascript1.3",
       "text/javascript1.4", "text/javascript1.5", "text/jscript", "text/livescript",
       "text/x-ecmascript", "text/x-javascript"});
  return type.empty() || std::ranges::any_of(kTypes, [type](std::string_view known) {
           return IsType(type, known);
         });
}

/// Read the code of an element and the line where it starts.
void ReadCode(const xml::XMLNode& element, const AddLineNumbers& addLineNumbers,
              ElementScript& script) {
  // SPEC: HTML, "child text content": the text of elements inside of the script does not count.
  // INVARIANT: All scripts together copy at most the text of the document. With the text of inner
  // elements, nested scripts would copy it once for each level.
  std::optional<SourceRange> start;
  for (std::optional<xml::XMLNode> child = element.firstChild(); child;
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      if (!start) {
        start = child->getNodeLocation();
      }
      script.code += std::string_view(child->value().value_or(RcString()));
    }
  }
  if (const auto line = addLineNumbers(start.value_or(script.location)).start.lineInfo) {
    script.line = static_cast<int>(line->line);
  }
}

ElementScript ReadScript(const svg::SVGScriptElement& element, const ScriptLimits& limits,
                         const AddLineNumbers& addLineNumbers) {
  ElementScript result;
  const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(element.entityHandle());
  if (!node) {
    return result;
  }
  if (const std::optional<SourceRange> location = node->getNodeLocation()) {
    result.location = addLineNumbers(*location);
  }
  if (element.href()) {
    result.notSupported = "Scripts from other files are not supported";
  } else if (const RcString type = element.scriptType(); !IsJavaScript(type)) {
    result.notSupported = IsType(type, "module") ? "Modules are not supported" : "";
  } else if (element.directTextSize().bytes > limits.sourceBytes) {
    result.notSupported = "The script is too long";
  } else {
    ReadCode(*node, addLineNumbers, result);
  }
  return result;
}

/// Get all `<script>` elements in document order.
std::vector<ElementScript> ReadScripts(const svg::SVGDocument& document, const ScriptLimits& limits,
                                       const AddLineNumbers& addLineNumbers) {
  std::vector<ElementScript> result;
  const svg::DocumentReadAccess access = document.readAccess();
  for (const svg::SVGElement& element : document.svgElement().querySelectorAll("script")) {
    if (const auto script = element.tryCast<svg::SVGScriptElement>()) {
      result.push_back(ReadScript(*script, limits, addLineNumbers));
    }
  }
  return result;
}

/// Get what an error is about. Every error that is not listed is a limit, which ends the engine.
DiagnosticKind KindOf(ScriptErrorType type) {
  switch (type) {
    case ScriptErrorType::Exception:
    case ScriptErrorType::SourceTooLong: return DiagnosticKind::ScriptError;
    case ScriptErrorType::StackTooSmall: return DiagnosticKind::ScriptLowStack;
    default: return DiagnosticKind::ScriptsStopped;
  }
}

ParseDiagnostic ToDiagnostic(const ScriptError& error, SourceRange location) {
  const std::string line = error.line ? " in line " + std::to_string(*error.line) : std::string();
  return ParseDiagnostic::Warning(RcString("Script error" + line + ": " + error.message), location,
                                  KindOf(error.type));
}

/**
 * Runs the scripts of one SVG document: its `<script>` elements, event attributes such as
 * `onclick`, event listeners and timers. The document owns this object.
 */
class DocumentScripts final : public svg::DocumentScriptHost {
public:
  /**
   * Start an engine for a document.
   *
   * @param document The document.
   * @param limits What the scripts can use.
   * @return The object, which has not \ref started if the limits are too low for an engine or this
   *     thread has too little free stack. For the stack, it has a diagnostic.
   */
  static std::shared_ptr<DocumentScripts> Create(svg::SVGDocument& document,
                                                 const ScriptLimits& limits);

  /// Whether there is an engine. If not, only \ref takeDiagnostics may be called.
  bool started() const { return bindings_ != nullptr; }

  void runEventAttribute(svg::DomEvent& event, std::string_view code) override;
  void setTime(double seconds) override;
  std::optional<double> nextTime() override;
  std::vector<ParseDiagnostic> takeDiagnostics() override;

  /// Run all `<script>` elements.
  void runElements(const svg::SVGDocument& document, const ScriptLimits& limits,
                   const AddLineNumbers& addLineNumbers);

private:
  /// Return whether this thread can enter the engine. Adds a diagnostic if not.
  bool canRun();

  /// Keep a diagnostic for \ref takeDiagnostics, unless there are too many. The error that ended
  /// all scripts is always kept.
  void addDiagnostic(ParseDiagnostic diagnostic);

  std::weak_ptr<svg::DocumentState> document_;
  donner::Mutex mutex_;
  std::vector<ParseDiagnostic> diagnostics_ DONNER_GUARDED_BY(mutex_);
  std::size_t droppedDiagnostics_ DONNER_GUARDED_BY(mutex_) = 0;
  std::unique_ptr<DomBindings> bindings_;  // INVARIANT: Deleted first, because it reports errors.
};

std::shared_ptr<DocumentScripts> DocumentScripts::Create(svg::SVGDocument& document,
                                                         const ScriptLimits& limits) {
  const auto scripts = std::make_shared<DocumentScripts>();
  scripts->document_ = document.handle();
  ScriptOptions options;
  options.limits = limits;
  scripts->bindings_ = DomBindings::Create(document, std::move(options),
                                           [self = scripts.get()](const ScriptError& error) {
                                             self->addDiagnostic(ToDiagnostic(error, NoLocation()));
                                           });
  return scripts;
}

void DocumentScripts::runElements(const svg::SVGDocument& document, const ScriptLimits& limits,
                                  const AddLineNumbers& addLineNumbers) {
  const auto end = std::chrono::steady_clock::now() + limits.loadTime;
  for (const ElementScript& script : ReadScripts(document, limits, addLineNumbers)) {
    if (script.notSupported) {
      if (!script.notSupported->empty()) {
        addDiagnostic(ParseDiagnostic::Warning(RcString(*script.notSupported), script.location,
                                               DiagnosticKind::ScriptError));
      }
      continue;
    }
    if (std::chrono::steady_clock::now() >= end) {
      addDiagnostic(ParseDiagnostic::Warning("The scripts together reached the time limit",
                                             script.location, DiagnosticKind::ScriptError));
      return;
    }
    const std::optional<ScriptError> error =
        bindings_->engine().run({.code = script.code, .line = script.line});
    if (error && error->type != ScriptErrorType::Stopped) {
      addDiagnostic(ToDiagnostic(*error, script.location));
    }
  }
}

void DocumentScripts::runEventAttribute(svg::DomEvent& event, std::string_view code) {
  bindings_->runEventAttribute(event, code);
}

bool DocumentScripts::canRun() {
  const svg::SVGDocumentHandle document = document_.lock();
  // INVARIANT: Another thread can be in the engine and wait for the document.
  if (document && document->currentThreadHasAccess()) {
    addDiagnostic(ParseDiagnostic::Warning(
        "Scripts cannot run while the thread holds access to the document", NoLocation()));
    return false;
  }
  return true;
}

void DocumentScripts::setTime(double seconds) {
  if (!canRun()) {
    return;
  }
  const std::optional<ScriptError> error =
      bindings_->setTime(std::chrono::duration<double>(seconds));
  if (error && error->type != ScriptErrorType::Stopped) {
    addDiagnostic(ToDiagnostic(*error, NoLocation()));
  }
}

std::optional<double> DocumentScripts::nextTime() {
  if (!canRun()) {
    return std::nullopt;
  }
  const std::optional<std::chrono::duration<double>> time = bindings_->nextTime();
  return time ? std::make_optional(time->count()) : std::nullopt;
}

std::vector<ParseDiagnostic> DocumentScripts::takeDiagnostics() {
  const donner::LockGuard lock(mutex_);
  if (const std::size_t dropped = std::exchange(droppedDiagnostics_, 0); dropped > 0) {
    diagnostics_.push_back(ParseDiagnostic::Warning(
        RcString(std::to_string(dropped) + " more script errors were dropped"),
        FileOffset::Offset(0)));
  }
  return std::exchange(diagnostics_, {});
}

void DocumentScripts::addDiagnostic(ParseDiagnostic diagnostic) {
  constexpr std::size_t kMaximumErrors = 100;
  const bool stoppedScripts = diagnostic.kind == DiagnosticKind::ScriptsStopped ||
                              diagnostic.kind == DiagnosticKind::ScriptLowStack;
  // INVARIANT: At most 101 diagnostics wait. The last place is only for the error that ended all
  // scripts, which comes once and must not be dropped.
  const std::size_t maximum = kMaximumErrors + (stoppedScripts ? 1 : 0);
  const donner::LockGuard lock(mutex_);
  if (diagnostics_.size() < maximum) {
    diagnostics_.push_back(std::move(diagnostic));
  } else {
    ++droppedDiagnostics_;
  }
}

}  // namespace

void RunDocumentScripts(svg::SVGDocument& document, const ScriptLimits& limits,
                        const AddLineNumbers& addLineNumbers, ParseWarningSink& warnings) {
  const std::shared_ptr<DocumentScripts> scripts = DocumentScripts::Create(document, limits);
  if (scripts->started()) {
    document.handle()->setScriptHost(scripts);
    scripts->runElements(document, limits, addLineNumbers);
    svg::DomEvent load("load");
    std::ignore = document.svgElement().dispatchEvent(load);
  }
  std::vector<ParseDiagnostic> diagnostics = scripts->takeDiagnostics();
  if (!scripts->started() && diagnostics.empty()) {
    warnings.add(ParseDiagnostic::Warning("Scripts need a higher memory or time limit to start",
                                          NoLocation(), DiagnosticKind::ScriptsStopped));
  }
  for (ParseDiagnostic& diagnostic : diagnostics) {
    warnings.add(std::move(diagnostic));
  }
}

}  // namespace donner::script
