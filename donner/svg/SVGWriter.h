#pragma once
/// @file

#include <string>

#include "donner/base/Expected.h"
#include "donner/base/xml/XMLWriter.h"

namespace donner::svg {

class SVGDocument;
class SVGElement;

/**
 * Write \p document as well-formed SVG/XML without adding formatting whitespace.
 * Refuses unrepresentable names or characters with \ref xml::WriteError instead of omitting them.
 *
 * Works on both parsed documents and documents built programmatically.
 *
 * Comments and processing instructions next to the root element are written in their order, as far
 * as the document has them. Those that are not well-formed but that the parser accepts, such as a
 * comment with two hyphens, are written as they are. An XML declaration and a document type
 * declaration are not written: the text is UTF-8, and it has the text of entities instead of
 * references to them.
 *
 * Elements without a prefix stay in or outside of the SVG namespace when the text is parsed again.
 * An element that was inserted at a place where the default namespace is another one gets an
 * `xmlns` attribute in the text:
 * ```
 * <s:svg xmlns:s="http://www.w3.org/2000/svg"><rect xmlns="http://www.w3.org/2000/svg"/></s:svg>
 * ```
 *
 * @param document Document to serialize.
 * @return Serialized SVG bytes, or a \ref xml::WriteError.
 */
Expected<std::string, xml::WriteError> WriteSvg(const SVGDocument& document);

/**
 * Write \p element with its subtree as well-formed XML without adding formatting whitespace, like
 * the `outerHTML` getter of the DOM.
 *
 * The text can be parsed without the document that it comes from. For this, the written element
 * declares its own namespace and every namespace prefix that element and attribute names in the
 * subtree use, if it only inherits them:
 * ```
 * // In <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
 * <use xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
 *      xlink:href="#a"/>
 * ```
 * Prefixes that no name uses are not declared. A prefix that has no declaration anywhere is written
 * as it is.
 *
 * The element can be outside of the document tree. A prefix that it does not declare then has the
 * meaning that it has on the root element of the document. Elements without a prefix stay in or
 * outside of the SVG namespace, whatever the default namespace of the root element is.
 *
 * If the namespace declaration for the prefix of the root `<svg>` element was removed, this
 * function writes that element without a declaration, while \ref WriteSvg(const SVGDocument&) adds
 * one.
 *
 * Generated content, such as the instances of a `<use>` element, and the nodes next to the root
 * element of the document are not written.
 *
 * @param element Element to serialize.
 * @return Serialized XML bytes, or a \ref xml::WriteError if a name or a string in the subtree
 *   cannot be written as XML.
 */
Expected<std::string, xml::WriteError> WriteSvg(const SVGElement& element);

}  // namespace donner::svg
