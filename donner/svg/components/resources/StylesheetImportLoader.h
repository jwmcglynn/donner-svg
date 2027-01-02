#pragma once
/// @file

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/css/MediaEnvironment.h"
#include "donner/css/Stylesheet.h"
#include "donner/css/parser/RuleParser.h"
#include "donner/svg/resources/UrlLoader.h"

namespace donner::svg::components {

struct StylesheetImportOrigin;

/**
 * Bounds applied to one document-wide `@import` resolution pass, across every stylesheet of the
 * document. Fetches are additionally charged against the document's existing external-fetch and
 * aggregate resource budgets by the caller.
 */
struct StylesheetImportBudget {
  /// Maximum nesting depth; a top-level import has depth 1.
  static constexpr std::size_t kMaximumDepth = 16;
  /// Maximum number of import loads, counting each occurrence (including repeats of one URL).
  static constexpr std::size_t kMaximumImports = 64;
  /// Maximum total bytes of imported CSS text, and of the URLs that are read to resolve `url()`
  /// values in it.
  static constexpr std::size_t kMaximumBytes = 2 * 1024 * 1024;

  std::size_t remainingImports = kMaximumImports;  ///< Import loads still permitted.
  std::size_t remainingBytes = kMaximumBytes;      ///< Bytes still permitted, as above.
  /// Parsed rules still permitted across all imported sheets: one stylesheet's worth in total.
  std::size_t remainingRules = css::parser::RuleParser::kMaximumRules;
  /// Parsed component values still permitted across all imported sheets.
  std::size_t remainingComponentValues = css::parser::RuleParser::kMaximumComponentValues;
  /// Set when a limit leaves out an import, a rule of an imported sheet or a URL in one. The caller
  /// also sets it when another limit refuses a fetch, and clears it.
  bool exceeded = false;

  /// Charge \p bytes to \ref remainingBytes. If they do not fit, nothing later fits either, and
  /// \ref exceeded is set.
  /// @return Whether the bytes fit.
  bool chargeBytes(std::size_t bytes) {
    if (bytes > remainingBytes) {
      remainingBytes = 0;
      exceeded = true;
      return false;
    }
    remainingBytes -= bytes;
    return true;
  }
};

/**
 * Fetch callback for one resolved import URL: returns the loaded bytes, or a diagnostic reason
 * (which must not contain the URL) when the resource is refused or unavailable.
 *
 * The callback receives the maximum number of bytes this import may still use, so oversized
 * responses can be rejected before they are retained.
 */
using StylesheetImportFetch = std::function<std::variant<UrlLoader::Result, RcString>(
    std::string_view url, std::size_t maximumBytes)>;

/**
 * Load the `@import` rules of \p stylesheet and, recursively, of the stylesheets they import.
 *
 * Top-level import URLs are document-relative and passed to \p fetch after dot-segment
 * normalization; nested imports resolve against the URL of the stylesheet that contains them, as
 * CSS specifies. Imports that would recurse into a stylesheet already being loaded on the current
 * path (a cycle), exceed \ref StylesheetImportBudget, cannot be resolved, fail to load, are not
 * UTF-8, or have a non-CSS data URL type are skipped with a warning. Relative `@font-face` source
 * URLs in an imported sheet are resolved against that sheet's URL. Warnings are reported at the
 * offset of the top-level import that led to them, in \p stylesheet's local CSS coordinates, and
 * never include URLs. Diagnostics from parsing imported text are not reported, since their offsets
 * refer to another resource.
 *
 * A relative `url()` value of `fill`, `stroke`, `cursor` or a custom property in an imported sheet
 * is resolved against the URL of that sheet, because the document can load a file from it. It
 * becomes empty and names nothing if it cannot be resolved.
 *
 * With a document URL, any other `url()` value in an imported sheet is changed if it means
 * something else relative to the document than relative to the sheet: `../drawing.svg#a` in
 * `css/theme.css`, which names an element of `drawing.svg` itself, becomes `#a`, and
 * `drawing.svg#a` becomes `css/drawing.svg#a`.
 *
 * Resolving a value counts toward \ref StylesheetImportBudget::kMaximumBytes. Past that limit, such
 * a value becomes empty and names nothing.
 *
 * @param stylesheet Stylesheet whose imports should be loaded.
 * @param media Environment for the media conditions of the imported stylesheets.
 * @param fetch Callback that loads one resolved URL.
 * @param budget Document-wide budget, decremented by this call.
 * @param warnings Sink receiving load diagnostics.
 * @param origins Optional destination for source positions of successful import occurrences.
 * @param documentUrl URL of the document as \ref ResolveDocumentUrl returns it, or empty.
 * @return Imported stylesheets in cascade order: each sheet follows the sheets it imports, in
 *   import order, and all precede \p stylesheet.
 */
std::vector<css::Stylesheet> LoadStylesheetImports(
    const css::Stylesheet& stylesheet, const css::MediaEnvironment& media,
    const StylesheetImportFetch& fetch, StylesheetImportBudget& budget, ParseWarningSink& warnings,
    std::vector<StylesheetImportOrigin>* origins = nullptr, std::string_view documentUrl = {});

}  // namespace donner::svg::components
