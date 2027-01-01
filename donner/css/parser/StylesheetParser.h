#pragma once
/// @file

#include <optional>
#include <string_view>

#include "donner/base/ParseWarningSink.h"
#include "donner/css/FontFace.h"
#include "donner/css/MediaEnvironment.h"
#include "donner/css/Stylesheet.h"
#include "donner/css/parser/ConditionParser.h"

namespace donner::css::parser {

/// Decides whether an entry of the `src` descriptor of an `@font-face` rule is supported. The entry
/// has a valid grammar; the decision is about its `format()` and `tech()`.
using SupportsFontSourceFn = bool (*)(const FontFaceSource& source);

/// What a stylesheet's conditional rules and `@font-face` sources are evaluated against.
struct StylesheetParserOptions {
  /// Environment of `@media` rules and import media queries. It can be changed after parsing with
  /// \ref StylesheetParser::ApplyMediaEnvironment.
  MediaEnvironment media;
  /// Decides which declarations `@supports` reports as supported. None are if this is null.
  SupportsDeclarationFn supportsDeclaration = nullptr;
  /**
   * Decides which entries of an `@font-face` rule's `src` descriptor are kept. A `src` descriptor
   * without a supported entry is invalid, so an earlier `src` descriptor of the same rule stays in
   * effect (https://www.w3.org/TR/css-fonts-4/#font-face-src-parsing).
   *
   * If this is null, every entry with a valid grammar is kept, and the last `src` descriptor with
   * such an entry is in effect. A caller that then uses only some of the entries can therefore end
   * up with none, although an earlier `src` descriptor has one that it could use.
   *
   * The choice between `src` descriptors is final when parsing ends, so the answer must be the same
   * wherever the stylesheet is used.
   */
  SupportsFontSourceFn supportsFontSource = nullptr;
};

/**
 * Parse a CSS stylesheet into a list of selectors and their associated declarations.
 */
class StylesheetParser {
public:
  /**
   * Parse a CSS stylesheet into a list of selectors and their associated declarations, as well as
   * `@font-face` rules.
   *
   * `@import` rules are retained in \ref Stylesheet::imports, in source order, with their URLs
   * exactly as authored; the parser never resolves or fetches them. Following the CSS Cascade 5
   * grammar, an import is valid only before every other retained rule except `@layer` statements
   * that precede the first import (`@charset` is consumed first). A bare `layer` modifier creates a
   * distinct anonymous layer and `layer(name)` references the named layer. An import whose
   * `supports()` condition is false is dropped. Imports that appear later, or have a malformed or
   * empty target, receive a bounded warning at the `@` token that never includes the target URL.
   *
   * `@media` and `@supports` rules may be nested in each other and in `@layer` blocks, within the
   * limits that apply to all nested rules. The contents of an `@supports` rule are kept only if its
   * condition is true. The contents of every `@media` rule are kept, and \ref Stylesheet exposes
   * those whose condition holds.
   *
   * A rule with too many component values, or with values that are nested too deeply, is dropped
   * alone, see \ref RuleParser::ParseStylesheet. So is a rule with too many or too deeply nested
   * cascade layers, and an `@namespace` rule after too many others; each of them has a warning of
   * its own. Every other limit ends the parse, and the rules before that point are kept, with one
   * warning for the stylesheet, at the first rule that is affected. If any limit drops content,
   * \ref Stylesheet::SecurityStats::rejected is set.
   *
   * An entry of an `@font-face` rule's `src` descriptor that does not match the grammar of CSS
   * Fonts 4 is dropped, and so is one that \ref StylesheetParserOptions::supportsFontSource
   * rejects.
   *
   * @param str Input stylesheet string.
   * @param warningSink Sink to collect warnings (e.g. invalid selectors).
   * @param options What conditional rules and `@font-face` sources are evaluated against.
   * @return Parsed stylesheet.
   */
  static Stylesheet Parse(std::string_view str, ParseWarningSink& warningSink,
                          const StylesheetParserOptions& options = {});

  /**
   * Reevaluate the media queries of a parsed stylesheet, without parsing it again.
   *
   * @param stylesheet Stylesheet to update.
   * @param environment Environment to evaluate against.
   * @return True if the rules, font faces or imports that apply may have changed.
   */
  static bool ApplyMediaEnvironment(Stylesheet& stylesheet, const MediaEnvironment& environment);

  /// A single replacement in the original stylesheet text.
  struct TextEdit {
    std::size_t offset;
    std::size_t removedLength;
    std::size_t insertedLength;
  };

  /**
   * Reparse a bounded qualified-rule window, or return nullopt for a full parse. A style rule with
   * nested rules always needs a full parse.
   * @param old Fully parsed stylesheet before the edit.
   * @param before Original stylesheet text.
   * @param after Updated stylesheet text.
   * @param edit Byte replacement in the original stylesheet.
   * @param changed Optional rule-window output, set only on success.
   */
  static std::optional<Stylesheet> TryReparseTextEdit(const Stylesheet& old,
                                                      std::string_view before,
                                                      std::string_view after, TextEdit edit,
                                                      EditedRuleWindow* changed = nullptr);
};

}  // namespace donner::css::parser
