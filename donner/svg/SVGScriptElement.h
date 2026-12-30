#pragma once
/// @file

#include <optional>

#include "donner/base/RcString.h"
#include "donner/base/RcStringOrRef.h"
#include "donner/svg/SVGElement.h"

namespace donner::svg {

/**
 * @page xml_script &lt;script&gt;
 *
 * Holds the text of a script, or refers to one with `href`. Donner keeps the element and its text
 * in every build, but runs it only in builds with the scripting setting, see \ref
 * GettingStartedScripts.
 *
 * - DOM object: SVGScriptElement
 * - SVG2 spec: https://www.w3.org/TR/SVG2/interact.html#ScriptElement
 *
 * ```xml
 * <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
 *   <circle id="dot" cx="50" cy="50" r="40"/>
 *   <script><![CDATA[
 *     document.getElementById("dot").setAttribute("fill", "green");
 *   ]]></script>
 * </svg>
 * ```
 *
 * The element and its children are never rendered. Text with `<` or `&` has to be in a CDATA
 * section or escaped, because SVG is XML.
 *
 * | Attribute     | Default | Description  |
 * | ------------: | :-----: | :----------- |
 * | `type`        | (empty) | Media type of the script. Empty means JavaScript. |
 * | `href`        | (none)  | [not loaded] URL of the script. `xlink:href` is accepted as an alias. |
 * | `crossorigin` | (none)  | [unsupported] How to request the script from another server. |
 */

/**
 * DOM object for a \ref xml_script element.
 *
 * Read the text of the script with \ref textContent, and replace it with \ref setTextContent.
 * A new text does not run, and neither does the script of an element that is created or inserted
 * after parsing.
 */
class SVGScriptElement : public SVGElement {
  friend class details::ElementFactory;

protected:
  /// Create an SVGScriptElement wrapper from an entity.
  explicit SVGScriptElement(EntityHandle handle) : SVGElement(handle) {}

  /**
   * Internal constructor to create the element on an existing \ref Entity.
   *
   * @param handle Entity handle.
   */
  static SVGScriptElement CreateOn(EntityHandle handle);

public:
  /// Element type.
  static constexpr ElementType Type = ElementType::Script;
  /// XML tag name, \ref xml_script.
  static constexpr std::string_view Tag{"script"};

  /**
   * Create a new \ref xml_script element.
   *
   * @param document Containing document.
   */
  static SVGScriptElement Create(SVGDocument& document) {
    DocumentMutationBatch mutation = CreateElementMutationBatch(document);
    DocumentWriteAccess& access = mutation.access();
    SVGScriptElement result = CreateOn(CreateEmptyEntity(access));
    return result;
  }

  /// Get the media type of the script, the `type` attribute. Empty if it is not set, which means
  /// JavaScript.
  RcString scriptType() const;

  /**
   * Set the media type of the script, the `type` attribute.
   *
   * @param type Media type, such as `text/javascript`.
   */
  void setType(const RcStringOrRef& type);

  /// Get the URL of the script, the `href` attribute or else `xlink:href`. Empty if neither is set.
  /// Donner does not load it.
  std::optional<RcString> href() const;

  /**
   * Set the URL of the script, the `href` attribute.
   *
   * @param value URL, or \c std::nullopt to remove `href` and `xlink:href`.
   */
  void setHref(const std::optional<RcString>& value);
};

}  // namespace donner::svg
