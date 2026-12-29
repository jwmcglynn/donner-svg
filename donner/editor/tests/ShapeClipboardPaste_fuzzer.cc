/// @file ShapeClipboardPaste_fuzzer.cc
///
/// Headless libFuzzer target for the editor's shape-clipboard PASTE path: the
/// deserialization of untrusted clipboard text and the DOM-first insertion of
/// that fragment into a destination document.
///
/// Clipboard content is fully attacker-controlled (a paste can carry any bytes
/// from any source). The pipeline exercised here is:
///
///   1. \ref ShapeClipboardPayload::parse decodes the headered wire format:
///      a metadata block (bounds doubles, an escaped comma-separated id list, a
///      group-selection flag) followed by an SVG fragment. Header-less text is
///      accepted as a best-effort raw fragment.
///   2. \ref pasteShapes validates the fragment, repairs colliding ids/references
///      on the parsed DOM/CSSOM, and inserts a wrapper `<g>` into the destination
///      document via `SVGDocument::insertElement`.
///
/// Oracles (both guarded behind successful upstream steps, never on failure):
///   - A payload that round-trips through \ref ShapeClipboardPayload::parse ->
///     toClipboardText -> parse must still yield a payload (the serializer must
///     not emit clipboard text its own parser rejects).
///   - When \ref pasteShapes succeeds, the source text of the destination must
///     re-parse cleanly with the engine parser, and so must the text that
///     \ref svg::WriteSvg writes for the document. A crash, a write error or a
///     re-parse failure means the paste insertion/id-rewrite produced invalid XML
///     from untrusted content - a real injection/correctness bug.
///
/// Parse and paste refusals (malformed clipboard, missing references, etc.) are
/// expected and never asserted on.

#include <fuzzer/FuzzedDataProvider.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Utils.h"
#include "donner/editor/EditorParseOptions.h"
#include "donner/editor/ShapeClipboardCommands.h"
#include "donner/editor/ShapeClipboardPayload.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGWriter.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {
namespace {

using svg::SVGDocument;
using svg::parser::SVGParser;
using svg::source::SourceView;

/// Upper bound on the fuzzer input size.
constexpr std::size_t kMaxInputSize = 65536;

/// Fixed destination document that pastes merge into. It declares a couple of ids so the paste path
/// exercises collision renaming and reference repair against a real destination.
constexpr std::string_view kDestinationSvg =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<svg xmlns=\"http://www.w3.org/2000/svg\" "
    "xmlns:xlink=\"http://www.w3.org/1999/xlink\" "
    "width=\"200\" height=\"200\" viewBox=\"0 0 200 200\">\n"
    "  <defs><linearGradient id=\"grad\"><stop offset=\"0\" stop-color=\"red\"/>"
    "</linearGradient></defs>\n"
    "  <g id=\"layer\"><rect id=\"box\" x=\"10\" y=\"10\" width=\"40\" height=\"40\" "
    "fill=\"url(#grad)\"/></g>\n"
    "</svg>\n";

/// Open the fixed destination document with a view of its source text, as the editor does.
SourceView OpenDestination() {
  SourceView::Options options;
  options.parseOptions = EditorParseOptions();
  ParseWarningSink sink = ParseWarningSink::Disabled();
  ParseResult<SourceView> opened = SourceView::Open(kDestinationSvg, sink, options);
  UTILS_RELEASE_ASSERT_MSG(!opened.hasError(), "the destination document failed to open");
  return std::move(opened).result();
}

/// Re-parse a merged paste source; assert it is valid XML the engine accepts.
void CheckMergedSourceReparses(std::string_view mergedSource) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  ParseResult<SVGDocument> reparsed = SVGParser::ParseSVG(mergedSource, sink, EditorParseOptions());
  UTILS_RELEASE_ASSERT_MSG(!reparsed.hasError(),
                           "pasteShapes produced updated source that failed to re-parse");
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const size_t clampedSize = std::min(size, kMaxInputSize);

  // NOLINTNEXTLINE: Allow reinterpret_cast, matches SVGParser_fuzzer.cc.
  const std::string_view clipboardText(reinterpret_cast<const char*>(data), clampedSize);

  const std::optional<ShapeClipboardPayload> payload = ShapeClipboardPayload::parse(clipboardText);
  if (!payload.has_value()) {
    // Empty/whitespace clipboard, or header-only text: nothing to paste.
    return 0;
  }

  // Idempotence oracle: the serializer must not emit clipboard text its own
  // parser then rejects.
  const std::string reserialized = payload->toClipboardText();
  const std::optional<ShapeClipboardPayload> reparsedPayload =
      ShapeClipboardPayload::parse(reserialized);
  UTILS_RELEASE_ASSERT_MSG(reparsedPayload.has_value(),
                           "toClipboardText produced text that ShapeClipboardPayload::parse "
                           "rejected");

  // Exercise both placement modes; each inserts into a fresh DOM document.
  for (const PastePlacement placement :
       {PastePlacement::EndOfRootOffset, PastePlacement::InFrontNoOffset}) {
    SourceView destination = OpenDestination();
    const PasteShapesResult result = pasteShapes(destination.document(), *payload, placement);
    if (!result.ok) {
      continue;
    }
    CheckMergedSourceReparses(destination.sourceText());

    // The view refuses to insert elements that cannot be written, so no input allows an error here.
    const auto written = svg::WriteSvg(destination.document());
    UTILS_RELEASE_ASSERT_MSG(written.has_value(), "WriteSvg failed after a paste that succeeded");
    CheckMergedSourceReparses(written.value());
  }

  return 0;
}

}  // namespace donner::editor
