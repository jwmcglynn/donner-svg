#pragma once
/// @file

#include <cstdint>

namespace donner::svg {

/**
 * SVG document processing mode, per SVG2 §2.7.1.
 *
 * Controls which features are available when processing a document. Select the mode of a
 * top-level document with \ref donner::svg::SVGDocument::Settings::processingMode when parsing.
 * Unless the host supplies its own \ref donner::svg::SVGDocument::Settings::svgParseCallback,
 * sub-documents referenced by `<image>` are parsed in \ref ProcessingMode::SecureStatic mode, so
 * they neither load external resources nor animate.
 *
 * Scripts run only in \ref ProcessingMode::DynamicInteractive, and only if Donner was built with
 * scripting. \ref donner::svg::parser::SVGParser::Options::runScripts turns them off for a
 * document.
 */
enum class ProcessingMode : uint8_t {
  /// Full features enabled (default for top-level documents), including external resources
  /// through the document's resource loader, animation, host event dispatch and host-scheduled
  /// animation begin and end.
  DynamicInteractive,
  /// No external resources. Authored animation timing runs, but host-scheduled animation begin and
  /// end and events for animations are rejected, and \ref donner::svg::DonnerController sends no
  /// events for input. An application can still call its own event listeners with
  /// \ref donner::svg::SVGElement::dispatchEvent.
  SecureAnimated,
  /// No external resources and no animation: animated values never apply.
  SecureStatic,
};

}  // namespace donner::svg
