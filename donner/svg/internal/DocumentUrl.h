#pragma once
/// @file
/// Internal bridge letting the editor change the URL of an open document, for example after
/// "Save As", without a new parse.

#include <string_view>

#include "donner/svg/SVGDocument.h"

namespace donner::svg::internal {

/**
 * Change the URL that \ref SVGDocument::Settings::documentUrl set, and invalidate everything that
 * was resolved with the old one. The source text does not change.
 *
 * Imported style sheets are read again when the document is next prepared for rendering, because
 * the URL decides what a `url()` value in them names. Files that are already loaded are not loaded
 * again, also if the new URL is in another folder.
 *
 * SVG files that the document already loaded keep the URL from their load, or none if the document
 * had none then. A file that refers to itself by its name alone, such as `a.svg#b` in
 * `icons/a.svg`, does not depend on this unless it has no URL. A reference with a scheme or through
 * a folder, such as `../icons/a.svg#b`, is still compared with the old URL.
 *
 * @param document Document to change.
 * @param documentUrl New URL, or empty for a document without one.
 * @return True if the URL changed.
 */
bool SetDocumentUrl(SVGDocument& document, std::string_view documentUrl);

}  // namespace donner::svg::internal
