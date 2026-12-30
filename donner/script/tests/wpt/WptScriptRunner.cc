#include "donner/script/tests/wpt/WptScriptRunner.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

#include "donner/base/FileUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/script/DomBindings.h"
#include "donner/script/ScriptEngine.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

namespace donner::script {

namespace {

/// What testharness.js needs before it can start, and Donner does not have. It must not add
/// anything else: a test that needs more has to fail, so that the feature shows up as missing.
///
/// `wptRunner` is for the runner and \ref kReport. Tests do not use it.
constexpr std::string_view kPrelude = R"js(
globalThis.wptRunner = {
  results: [],
  harness: null,
  listeners: [],

  // Called once, with the path of the test.
  start(path) {
    const { listeners } = this;
    const additions = {
      // The global object has no name.
      window: globalThis,
      self: globalThis,
      // testharness.js walks up the parent windows.
      parent: globalThis,
      // Tests without a name are named after it.
      location: { pathname: path },
      // The global object is not an event target. testharness.js waits for `load` and `error`.
      addEventListener(type, callback) {
        listeners.push({ type, callback });
      },
      removeEventListener(type, callback) {
        const same = (other) => other.type === type && other.callback === callback;
        const index = listeners.findIndex(same);
        if (index >= 0) {
          listeners.splice(index, 1);
        }
      },
    };
    for (const name of Object.keys(additions)) {
      if (name in globalThis) {
        throw new Error(`Donner has '${name}' now. Remove it from kPrelude.`);
      }
      globalThis[name] = additions[name];
    }
  },

  // Nothing in Donner sends events to the global object, so the runner does.
  send(type, fields) {
    const event = Object.assign(new Event(type), fields);
    const callbacks = this.listeners.filter((other) => other.type === type)
      .map((other) => other.callback);
    // Tests set `window.onload`, which is a plain property here.
    const handler = globalThis[`on${type}`];
    if (typeof handler === "function") {
      callbacks.push(handler);
    }
    for (const callback of callbacks) {
      try {
        callback.call(globalThis, event);
      } catch (error) {
        if (type !== "error") {
          this.send("error", { message: String(error) });
        }
      }
    }
  },
};
)js";

/// Takes the place of `/resources/testharnessreport.js`, which upstream leaves to each engine.
/// Gives the results to the runner.
constexpr std::string_view kReport = R"js(
(function () {
  const encode = (text) => encodeURIComponent(String(text ?? "").toWellFormed());
  const describe = (test) => `${test.status} ${encode(test.name)} ${encode(test.message)}`;

  // The table of results needs HTML elements.
  setup({ output: false });
  add_result_callback((test) => wptRunner.results.push(describe(test)));
  add_completion_callback((tests, harness) => {
    // This list also has the tests that did not end.
    wptRunner.results = tests.map(describe);
    wptRunner.harness = `${harness.status} ${encode(harness.message)}`;
  });
})();
)js";

/// The viewport of web-platform-tests.
constexpr int kViewportWidth = 800;
constexpr int kViewportHeight = 600;

constexpr int kFramesPerSecond = 60;

/// Later than the longest time after which testharness.js ends a test, which is 60 seconds.
constexpr int kLastFrame = 70 * kFramesPerSecond;

constexpr std::size_t kMaximumFileSize = 4 * 1024 * 1024;

/// Read a file, or return nothing if there is none.
std::optional<std::string> ReadFile(const std::filesystem::path& path) {
  FileReadResult result = ReadFileBounded(path, kMaximumFileSize);
  std::string* const text = std::get_if<std::string>(&result);
  return text != nullptr ? std::make_optional(std::move(*text)) : std::nullopt;
}

/// Get the file that a URL in \p document stands for, or nothing if it is not below \p root.
std::optional<std::filesystem::path> ResolveUrl(const std::filesystem::path& root,
                                                const std::filesystem::path& document,
                                                std::string_view url) {
  // Joining with an absolute path, as in `//etc/x`, drops the root. The check below refuses it.
  std::filesystem::path file =
      (url.starts_with('/') ? root / url.substr(1) : document.parent_path() / url)
          .lexically_normal();
  const std::filesystem::path relative = file.lexically_relative(root.lexically_normal());
  if (relative.empty() || *relative.begin() == "..") {
    return std::nullopt;
  }
  return file;
}

/// Read the file that a URL in \p document stands for, or return nothing if there is none.
std::optional<std::string> ReadUrl(const std::filesystem::path& root,
                                   const std::filesystem::path& document, std::string_view url) {
  const std::optional<std::filesystem::path> file = ResolveUrl(root, document, url);
  return file ? ReadFile(*file) : std::nullopt;
}

/// Loads the resources of a document from the folder of the tests.
class WptResourceLoader final : public svg::ResourceLoaderInterface {
public:
  WptResourceLoader(std::filesystem::path root, std::filesystem::path document)
      : root_(std::move(root)), document_(std::move(document)) {}

  std::variant<std::vector<std::uint8_t>, svg::ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    const std::optional<std::string> data = ReadUrl(root_, document_, url);
    if (!data) {
      return svg::ResourceLoaderError::NotFound;
    }
    return std::vector<std::uint8_t>(data->begin(), data->end());
  }

private:
  std::filesystem::path root_;
  std::filesystem::path document_;
};

/// A script of a document.
struct Script {
  std::optional<std::string> url;  ///< Where it is, if it is not in the document.
  std::string code;                ///< Text of the element.
  bool isModule = false;           ///< Whether its type is `module`.
};

/// Whether an element is a `script` of SVG or HTML.
bool IsScript(const xml::XMLNode& node) {
  constexpr std::array<std::string_view, 2> kNamespaces = {"http://www.w3.org/2000/svg",
                                                           "http://www.w3.org/1999/xhtml"};
  if (node.type() != xml::XMLNode::Type::Element ||
      std::string_view(node.tagName().name) != "script") {
    return false;
  }
  const RcString uri = node.getNamespaceUri(node.tagName().namespacePrefix).value_or(RcString());
  return std::ranges::find(kNamespaces, std::string_view(uri)) != kNamespaces.end();
}

Script ReadScript(const xml::XMLNode& element) {
  Script result;
  for (const xml::XMLQualifiedNameRef& name :
       {xml::XMLQualifiedNameRef("src"), xml::XMLQualifiedNameRef("href"),
        xml::XMLQualifiedNameRef("xlink", "href")}) {
    if (const std::optional<RcString> url = element.getAttribute(name)) {
      result.url = std::string(std::string_view(*url));
      break;
    }
  }
  result.isModule = element.getAttribute("type").value_or(RcString()) == "module";
  for (std::optional<xml::XMLNode> child = element.firstChild(); child;
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      result.code += std::string_view(child->value().value_or(RcString()));
    }
  }
  return result;
}

/// Add the scripts below \p parent to \p scripts, in document order.
void FindScripts(const xml::XMLNode& parent, std::vector<Script>& scripts) {
  for (std::optional<xml::XMLNode> child = parent.firstChild(); child;
       child = child->nextSibling()) {
    if (IsScript(*child)) {
      scripts.push_back(ReadScript(*child));
    } else {
      FindScripts(*child, scripts);
    }
  }
}

/// Write a text as a string of JavaScript.
std::string Quote(std::string_view text) {
  std::string result = "\"";
  for (const char character : text) {
    if (character == '\n') {
      result += "\\n";
    } else if (character == '\r') {
      result += "\\r";
    } else {
      if (character == '"' || character == '\\') {
        result += '\\';
      }
      result += character;
    }
  }
  return result + '"';
}

/// Take the text up to the next \p separator from the start of \p text.
std::string_view TakeUntil(std::string_view& text, char separator) {
  const std::size_t length = std::min(text.find(separator), text.size());
  const std::string_view result = text.substr(0, length);
  text.remove_prefix(std::min(length + 1, text.size()));
  return result;
}

std::size_t ToNumber(std::string_view text) {
  std::size_t result = 0;
  std::from_chars(text.data(), text.data() + text.size(), result);
  return result;
}

/// Undo `encodeURIComponent`.
std::string Decode(std::string_view text) {
  std::string result;
  while (!text.empty()) {
    if (text.front() == '%' && text.size() >= 3) {
      std::uint8_t byte = 0;
      std::from_chars(text.data() + 1, text.data() + 3, byte, 16);
      result += static_cast<char>(byte);
      text.remove_prefix(3);
    } else {
      result += text.front();
      text.remove_prefix(1);
    }
  }
  return result;
}

/// Runs the scripts of one document.
class DocumentRun {
public:
  DocumentRun(const std::filesystem::path& root, std::filesystem::path file,
              svg::SVGDocument document, WptResult& result)
      : root_(root), file_(std::move(file)), document_(std::move(document)), result_(result) {
    ScriptOptions options;
    // INVARIANT: The limits do not depend on the speed of the computer, or the result would.
    options.limits.runTime = std::chrono::hours(1);
    options.limits.timeChecks = 200'000;
    options.limits.memoryBytes = 64 * 1024 * 1024;
    bindings_ = DomBindings::Create(document_, std::move(options),
                                    [this](const ScriptError& error) { errors_.push_back(error); });
  }

  /// Run the test to its end and write the result.
  void run(std::string_view test, const std::vector<Script>& scripts) {
    if (bindings_ == nullptr) {
      result_.message = "Cannot start the engine";
      return;
    }
    std::optional<ScriptError> error = bindings_->engine().run({.code = kPrelude});
    if (!error) {
      error = bindings_->engine().run({.code = "wptRunner.start(" + Quote(test) + ")"});
    }
    if (error) {
      result_.message = error->message;
      return;
    }

    result_.status = WptFileStatus::NotFinished;
    for (const Script& script : scripts) {
      runScript(script);
    }
    if (!isDone()) {
      report(send("load", "{}"));
    }
    for (int frame = 1; frame <= kLastFrame && !isDone(); ++frame) {
      const double seconds = static_cast<double>(frame) / kFramesPerSecond;
      document_.setTime(seconds);
      report(bindings_->setTime(std::chrono::duration<double>(seconds)));
    }
    if (result_.status == WptFileStatus::NotFinished && result_.message.empty()) {
      result_.message = "The harness did not end";
    }
  }

private:
  bool isDone() const { return result_.status != WptFileStatus::NotFinished; }

  void runScript(const Script& script) {
    if (isDone()) {
      return;
    }
    if (script.isModule) {
      result_.notes.push_back("Did not run a module");
      return;
    }
    if (!script.url) {
      report(bindings_->engine().run({.code = script.code}));
      return;
    }
    if (*script.url == "/resources/testharnessreport.js") {
      report(bindings_->engine().run({.code = kReport}));
    } else if (const std::optional<std::string> code = ReadUrl(root_, file_, *script.url)) {
      report(bindings_->engine().run({.code = *code}));
    } else {
      result_.notes.push_back("Did not find " + *script.url);
    }
  }

  /// Send an event to the listeners and the event handler of the window.
  std::optional<ScriptError> send(std::string_view type, std::string_view fields) {
    return bindings_->engine().run(
        {.code = "wptRunner.send(" + Quote(type) + ", " + std::string(fields) + ")"});
  }

  /// Handle the result of a call of the engine, and the errors of the functions that it called.
  void report(std::optional<ScriptError> error) {
    std::vector<ScriptError> errors = std::exchange(errors_, {});
    if (error) {
      errors.push_back(*error);
    }
    for (const ScriptError& item : errors) {
      if (result_.message.empty()) {
        result_.message = item.message;
      }
      // SPEC: HTML, "report an exception": the global object gets an `error` event.
      error = send("error", "{message: " + Quote(item.message) + "}");
      if (error && error->type == ScriptErrorType::Exception) {
        result_.notes.push_back("Cannot send an error event: " + error->message);
      }
    }
    if (bindings_->engine().stopped()) {
      result_.status = WptFileStatus::LimitReached;
      return;
    }
    readResults();
  }

  /// Get the value of an expression, which has to be a short text in ASCII.
  std::string evaluate(std::string_view expression) {
    constexpr std::string_view kMark = "value:";
    const std::optional<ScriptError> error = bindings_->engine().run(
        {.code = "throw " + Quote(kMark) + " + (" + std::string(expression) + ")"});
    // INVARIANT: An error of the expression must not look like a result.
    UTILS_RELEASE_ASSERT_MSG(error && error->message.starts_with(kMark),
                             "The runner cannot read the results");
    return error->message.substr(kMark.size());
  }

  /// Get the value of an expression, which has to be a text in ASCII. This needs several calls,
  /// because the engine cuts long messages.
  std::string evaluateLong(const std::string& expression) {
    constexpr std::size_t kPartLength = 3000;
    std::string result;
    while (true) {
      const std::string part =
          evaluate("(" + expression + ").substr(" + std::to_string(result.size()) + ", " +
                   std::to_string(kPartLength) + ")");
      result += part;
      if (part.size() < kPartLength) {
        return result;
      }
    }
  }

  /// Copy the results that the scripts have so far, because they are gone if the engine ends.
  void readResults() {
    if (isDone()) {
      return;
    }
    const std::string state = evaluate("`${wptRunner.harness ?? ''},${wptRunner.results.length}`");
    if (state == state_) {
      return;
    }
    state_ = state;

    const std::string text = evaluateLong("wptRunner.results.join('\\n')");
    result_.subtests.clear();
    for (std::string_view rest = text; !rest.empty();) {
      std::string_view line = TakeUntil(rest, '\n');
      const auto status = static_cast<WptStatus>(ToNumber(TakeUntil(line, ' ')));
      const std::string_view name = TakeUntil(line, ' ');
      result_.subtests.push_back({Decode(name), status, Decode(line)});
    }

    const std::string harness = evaluateLong("wptRunner.harness ?? ''");
    if (!harness.empty()) {
      std::string_view rest = harness;
      // The first values of the enum are the numbers of testharness.js.
      result_.status = static_cast<WptFileStatus>(ToNumber(TakeUntil(rest, ' ')));
      result_.message = Decode(rest);
    }
  }

  const std::filesystem::path& root_;
  std::filesystem::path file_;
  svg::SVGDocument document_;
  WptResult& result_;
  std::vector<ScriptError> errors_;  ///< Errors of listeners and timers that wait for \ref report.
  std::string state_;                ///< What \ref readResults saw last.
  std::unique_ptr<DomBindings> bindings_;
};

}  // namespace

std::ostream& operator<<(std::ostream& os, WptStatus status) {
  switch (status) {
    case WptStatus::Pass: return os << "PASS";
    case WptStatus::Fail: return os << "FAIL";
    case WptStatus::Timeout: return os << "TIMEOUT";
    case WptStatus::NotRun: return os << "NOTRUN";
    case WptStatus::PreconditionFailed: return os << "PRECONDITION_FAILED";
  }
  return os << "WptStatus(" << static_cast<int>(status) << ")";
}

std::ostream& operator<<(std::ostream& os, WptFileStatus status) {
  switch (status) {
    case WptFileStatus::Ok: return os << "OK";
    case WptFileStatus::Error: return os << "ERROR";
    case WptFileStatus::Timeout: return os << "TIMEOUT";
    case WptFileStatus::PreconditionFailed: return os << "PRECONDITION_FAILED";
    case WptFileStatus::NotFinished: return os << "NOT_FINISHED";
    case WptFileStatus::LimitReached: return os << "LIMIT_REACHED";
    case WptFileStatus::NotLoaded: return os << "NOT_LOADED";
  }
  return os << "WptFileStatus(" << static_cast<int>(status) << ")";
}

WptResult RunWptScriptTest(const std::filesystem::path& root, std::string_view test) {
  WptResult result;
  const std::filesystem::path file = root / test;
  const std::optional<std::string> source = ReadFile(file);
  if (!source) {
    result.message = "Cannot read the file";
    return result;
  }

  ParseResult<xml::XMLDocument> maybeXml = xml::XMLParser::Parse(*source);
  if (maybeXml.hasError()) {
    result.message = std::string(std::string_view(maybeXml.error().reason));
    return result;
  }
  const xml::XMLDocument xmlDocument = std::move(maybeXml).result();
  std::vector<Script> scripts;
  FindScripts(xmlDocument.root(), scripts);

  svg::SVGDocument::Settings settings;
  settings.resourceLoader = std::make_unique<WptResourceLoader>(root, file);
  ParseWarningSink warnings;
  svg::parser::SVGParser::Options options;
  // INVARIANT: The runner runs the scripts itself. If the parser did so too, each would run twice.
  options.runScripts = false;
  ParseResult<svg::SVGDocument> maybeDocument =
      svg::parser::SVGParser::ParseSVG(*source, warnings, options, std::move(settings));
  if (maybeDocument.hasError()) {
    result.message = std::string(std::string_view(maybeDocument.error().reason));
    return result;
  }
  svg::SVGDocument document = std::move(maybeDocument).result();
  document.setCanvasSize(kViewportWidth, kViewportHeight);
  DocumentRun(root, file, std::move(document), result).run("/" + std::string(test), scripts);
  return result;
}

}  // namespace donner::script
