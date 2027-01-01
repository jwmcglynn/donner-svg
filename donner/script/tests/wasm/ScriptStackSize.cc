/// @file
/// Parses SVG documents in WebAssembly modules with different amounts of stack.
///
/// Scripts do not run if the thread has too little free stack. This program prints what happened to
/// a document with scripts, to the next one without scripts, and to one whose timer is due on a
/// thread with less stack than the main thread. `script_stack_size_test.py` runs it in each module.

#include <pthread.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/script/tests/wasm/EndlessScriptLimits.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererTinySkia.h"

namespace {

using donner::DiagnosticKind;
using donner::ParseDiagnostic;
using donner::ParseWarningSink;
using donner::svg::SVGDocument;

/// Has a blue square, two scripts and an event attribute.
constexpr std::string_view kScripts = R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8" onload="1">
      <rect width="8" height="8" fill="#0080ff"/>
      <script>document.documentElement.setAttribute('ran', 'yes')</script>
      <script>document.documentElement.setAttribute('ran', 'yes')</script>
    </svg>)";

constexpr std::string_view kNoScripts = R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <rect width="8" height="8" fill="#ff8000"/>
    </svg>)";

constexpr std::string_view kTimer = R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <script>setTimeout(() => document.documentElement.setAttribute('ran', 'yes'), 1000)</script>
    </svg>)";

/// Stack of the thread, less than scripts need.
constexpr std::size_t kThreadStackBytes = 128 * 1024;

/// Parse a document. Ends the program if it is not valid.
SVGDocument Parse(std::string_view source, ParseWarningSink& warnings) {
  donner::svg::parser::SVGParser::Options options;
  options.scriptLimits = donner::script::EndlessScriptLimits();
  auto result = donner::svg::parser::SVGParser::ParseSVG(source, warnings, options);
  return std::move(result.result());
}

/// Draw the document and get the color in its center, as `rrggbbaa`.
std::string CenterColor(SVGDocument& document) {
  donner::svg::RendererTinySkia renderer;
  renderer.draw(document);
  const auto bitmap = renderer.takeSnapshot();
  constexpr std::size_t kBytesPerPixel = 4;
  const std::size_t center = 4 * bitmap.rowBytes + 4 * kBytesPerPixel;
  if (bitmap.pixels.size() < center + kBytesPerPixel) {
    return "none";
  }
  const std::uint8_t* const pixel = bitmap.pixels.data() + center;
  char text[9];
  std::snprintf(text, sizeof(text), "%02x%02x%02x%02x", pixel[0], pixel[1], pixel[2], pixel[3]);
  return text;
}

/// Print one line about a document.
void Print(std::string_view name, SVGDocument& document,
           std::span<const ParseDiagnostic> diagnostics) {
  std::ostringstream errors;
  for (const ParseDiagnostic& diagnostic : diagnostics) {
    const bool isStack = diagnostic.kind == DiagnosticKind::ScriptLowStack;
    errors << '[' << (isStack ? "stack: " : "") << diagnostic.reason << ']';
  }
  const bool ran = document.svgElement().getAttribute("ran").has_value();
  std::printf("%.*s ran=%d color=%s errors=%s\n", static_cast<int>(name.size()), name.data(), ran,
              CenterColor(document).c_str(), errors.str().c_str());
  std::fflush(stdout);
}

void ParseAndPrint(std::string_view name, std::string_view source) {
  ParseWarningSink warnings;
  SVGDocument document = Parse(source, warnings);
  Print(name, document, warnings.warnings());
}

void* SetTime(void* document) {
  static_cast<SVGDocument*>(document)->setTime(2);
  return nullptr;
}

/// Set the time on a thread with little stack, and then again on this one. The first call ends the
/// scripts, so the second one reports nothing.
void RunTimerOnThread() {
  ParseWarningSink warnings;
  SVGDocument document = Parse(kTimer, warnings);
  document.setThreadingMode(donner::svg::ThreadingMode::ConcurrentDom);
  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, kThreadStackBytes);
  pthread_t thread;
  const int result = pthread_create(&thread, &attributes, &SetTime, &document);
  pthread_attr_destroy(&attributes);
  if (result != 0) {
    std::printf("THREAD did not start\n");
    return;
  }
  pthread_join(thread, nullptr);
  document.setTime(3);
  Print("THREAD", document, document.takeScriptDiagnostics());
}

}  // namespace

int main() {
  ParseAndPrint("SCRIPTS", kScripts);
  ParseAndPrint("NO_SCRIPTS", kNoScripts);
  RunTimerOnThread();
}
