#include "donner/svg/parser/SVGParser.h"

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/encoding/Decompress.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/script/DocumentScripts.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/ElementAttributeApply.h"
#include "donner/svg/ElementFactory.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#ifdef DONNER_LOTTIE_ENABLED
#include "donner/lottie/LottieAnimation.h"
#include "donner/lottie/LottiePlayer.h"
#include "donner/svg/components/resources/LottieImage.h"
#endif
#include "donner/svg/components/style/SelectorContent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"
#include "donner/svg/parser/details/SVGParserContext.h"

namespace donner::svg::parser {

using xml::XMLNode;
using xml::XMLParser;
using xml::XMLQualifiedNameRef;

namespace {

constexpr std::size_t kEstimatedProjectionBytesPerChunk = 64;

std::string_view XmlNodeTypeName(XMLNode::Type type) {
  switch (type) {
    case XMLNode::Type::Document: return "Document";
    case XMLNode::Type::Element: return "Element";
    case XMLNode::Type::Data: return "Data";
    case XMLNode::Type::CData: return "CData";
    case XMLNode::Type::Comment: return "Comment";
    case XMLNode::Type::DocType: return "DocType";
    case XMLNode::Type::ProcessingInstruction: return "ProcessingInstruction";
    case XMLNode::Type::XMLDeclaration: return "XMLDeclaration";
  }
  return "Unknown";
}

bool CheckedAdd(std::size_t& total, std::size_t value) {
  if (value > std::numeric_limits<std::size_t>::max() - total) {
    return false;
  }
  total += value;
  return true;
}

bool ReserveContentProjection(SVGParserContext& context, EntityHandle handle,
                              std::size_t contentBytes, std::size_t chunkCount,
                              components::ParsedPayloadResourceBudget::Category category,
                              std::string_view description, std::size_t* reservedBytes = nullptr) {
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  std::size_t estimatedBytes = contentBytes;
  if (chunkCount > context.options().maximumContentProjectionChunks ||
      chunkCount > std::numeric_limits<std::size_t>::max() / kEstimatedProjectionBytesPerChunk ||
      !CheckedAdd(estimatedBytes, chunkCount * kEstimatedProjectionBytesPerChunk)) {
    // INVARIANT: Only a `<style>` keeps this refusal in the budget. A text has a
    // TextPartsOverLimitComponent, and a descriptive text is never drawn.
    if (category == components::ParsedPayloadResourceBudget::Category::Stylesheet) {
      budget.recordRefusal(handle.entity(), category);
    } else {
      budget.recordRejection();
    }
  } else if (budget.reserve(handle.entity(), estimatedBytes, category)) {
    if (reservedBytes != nullptr) {
      *reservedBytes = estimatedBytes;
    }
    return true;
  }

  ParseDiagnostic warning;
  warning.reason = std::string(description) + " exceeds the document content-projection budget";
  context.addWarning(std::move(warning));
  return false;
}

bool ReserveAttributePayload(SVGParserContext& context, EntityHandle handle) {
  if (components::ReserveAttributes(handle)) {
    return true;
  }
  ParseDiagnostic warning;
  warning.reason = "Attributes exceed the document parsed-payload budget";
  context.addWarning(std::move(warning));
  return false;
}

bool IsWhitespaceDataNode(const XMLNode& node) {
  if (node.type() != XMLNode::Type::Data) {
    return false;
  }
  const std::optional<RcString> value = node.value();
  return !value.has_value() ||
         std::string_view(*value).find_first_not_of(" \t\r\n") == std::string_view::npos;
}

bool ShouldKeepNonElementNode(const std::optional<SVGElement>& parent, const XMLNode& node,
                              bool preserveWhitespaceDataNodes) {
  const XMLNode::Type type = node.type();
  if (!parent.has_value()) {
    return preserveWhitespaceDataNodes &&
           (type == XMLNode::Type::DocType || type == XMLNode::Type::XMLDeclaration ||
            type == XMLNode::Type::Comment || type == XMLNode::Type::ProcessingInstruction);
  }
  if (type == XMLNode::Type::Data) {
    return preserveWhitespaceDataNodes || !IsWhitespaceDataNode(node);
  }
  return type == XMLNode::Type::CData || type == XMLNode::Type::Comment ||
         type == XMLNode::Type::ProcessingInstruction;
}

bool ElementPreservesWhitespaceChildren(const SVGElement& element) {
  switch (element.type()) {
    case ElementType::Text:
    case ElementType::TSpan:
    case ElementType::TextPath:
    case ElementType::Script:
    case ElementType::Style:
    case ElementType::Title:
    case ElementType::Desc:
    case ElementType::Metadata: return true;
    default: return false;
  }
}

struct ProjectedTextSize {
  std::size_t contentBytes = 0;
  std::size_t chunkCount = 0;
};

/// Measure direct text children before reserving their projected storage.
/// @param element Element whose payload budget records an overflow rejection.
/// @param node XML parent containing the source children.
/// @param includeElementChunks Whether nested elements need empty text-chunk markers.
/// @return Content bytes and chunk count, or nullopt after recording an overflow rejection.
std::optional<ProjectedTextSize> MeasureProjectedText(SVGElement element, const XMLNode& node,
                                                      bool includeElementChunks) {
  ProjectedTextSize size;
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == XMLNode::Type::Data || child->type() == XMLNode::Type::CData) {
      ++size.chunkCount;
      if (auto value = child->value(); value && !CheckedAdd(size.contentBytes, value->size())) {
        auto& budget = element.unsafeEntityHandle()
                           .registry()
                           ->ctx()
                           .get<components::ParsedPayloadResourceBudget>();
        budget.recordRejection();
        return std::nullopt;
      }
    } else if (includeElementChunks && child->type() == XMLNode::Type::Element) {
      ++size.chunkCount;
    }
  }
  return size;
}

void ParseTextContents(SVGParserContext& context, SVGElement element, const XMLNode& node) {
  const std::optional<ProjectedTextSize> size = MeasureProjectedText(element, node, true);
  if (!size) {
    return;
  }
  const EntityHandle handle = element.unsafeEntityHandle();
  if (size->chunkCount > context.options().maximumContentProjectionChunks) {
    handle.emplace_or_replace<components::TextPartsOverLimitComponent>(size->chunkCount);
  }
  if (!ReserveContentProjection(context, handle, size->contentBytes, size->chunkCount,
                                components::ParsedPayloadResourceBudget::Category::ProjectedText,
                                "Text content")) {
    return;
  }

  components::ProjectDirectText(handle.get_or_emplace<components::TextComponent>(), handle,
                                size->contentBytes);
}

template <typename T>
concept HasPathLength =
    requires(T element, std::optional<double> value) { element.setPathLength(value); };

SourceRange MapStylesheetWarning(SVGParserContext& context,
                                 const components::StylesheetSourceMap& sourceMap,
                                 const SourceRange& range) {
  std::optional<SourceRange> mapped;
  if (range.start == range.end) {
    if (const auto point = sourceMap.mapPointToDocumentSource(range.start)) {
      mapped = SourceRange{*point, *point};
    }
  } else {
    mapped = sourceMap.mapToDocumentSource(range);
  }
  return mapped ? context.documentSourceRange(*mapped) : range;
}

void ParseStylesheetWithWarnings(SVGParserContext& context,
                                 components::StylesheetComponent& component,
                                 std::string_view source,
                                 components::StylesheetSourceMap sourceMap) {
  ParseWarningSink warnings =
      context.warningsEnabled() ? ParseWarningSink() : ParseWarningSink::Disabled();
  component.parseStylesheet(source, std::move(sourceMap), warnings);
  warnings.mapSourceRanges([&](const SourceRange& range) {
    return MapStylesheetWarning(context, component.sourceMap, range);
  });
  context.addRecoverableWarnings(std::move(warnings));
}

/**
 * Measure direct text and CDATA children of a `<style>` element, warning and skipping unexpected
 * child nodes without reading their descendants.
 *
 * @param context Parser context receiving warnings for skipped child nodes.
 * @param node The `<style>` XML node whose direct children are inspected.
 * @return Content size and chunk count, or an error if the total byte count overflows.
 */
ParseResult<ProjectedTextSize> MeasureStyleContents(SVGParserContext& context,
                                                    const XMLNode& node) {
  ProjectedTextSize size;
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    const XMLNode::Type type = child->type();
    if (type == XMLNode::Type::Data || type == XMLNode::Type::CData) {
      ++size.chunkCount;
      if (auto value = child->value(); value && !CheckedAdd(size.contentBytes, value->size())) {
        return ParseDiagnostic::Error("Stylesheet content size overflow", FileOffset::Offset(0));
      }
      continue;
    }
    if (type == XMLNode::Type::Comment) {
      continue;
    }
    if (context.warningsEnabled()) {
      context.addWarning(ParseDiagnostic::Warning(
          RcString("Unexpected <style> element contents, expected text or CDATA, found '" +
                   std::string(XmlNodeTypeName(type)) + "'"),
          child->sourceStartOffset().value_or(FileOffset::Offset(0))));
    }
  }
  return size;
}

/// Release the bytes of the stylesheet of \p style, which is not in use.
void ReleaseStylesheetPayload(EntityHandle style) {
  auto& budget = style.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  (void)budget.reserve(style.entity(), 0,
                       components::ParsedPayloadResourceBudget::Category::Stylesheet);
}

/// Release the bytes of the stylesheet of \p style, and warn that the parsed-payload budget has no
/// room for it.
void DropStylesheetOverBudget(SVGParserContext& context, EntityHandle style) {
  ReleaseStylesheetPayload(style);
  ParseDiagnostic warning;
  warning.reason = "Stylesheet exceeds the document parsed-payload budget";
  context.addWarning(std::move(warning));
}

/// Whether the parsed-payload budget admits parsing \p contentBytes of CSS. Warns if it does not.
bool AdmitStylesheetParse(SVGParserContext& context, EntityHandle style, std::size_t contentBytes,
                          std::size_t projectedSourceBytes) {
  using components::ParsedPayloadResourceBudget;
  auto& payloadBudget = style.registry()->ctx().get<ParsedPayloadResourceBudget>();
  const std::optional<std::size_t> preflightBytes =
      ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(contentBytes,
                                                                    projectedSourceBytes);
  if (preflightBytes.has_value() &&
      payloadBudget.canReserve(style.entity(), *preflightBytes,
                               ParsedPayloadResourceBudget::Category::Stylesheet)) {
    return true;
  }
  payloadBudget.recordRefusal(style.entity(), ParsedPayloadResourceBudget::Category::Stylesheet);
  DropStylesheetOverBudget(context, style);
  return false;
}

/// Concatenate the text and CDATA children of a `<style>` element. There can be several, since
/// whitespace between CDATA sections is kept.
std::string CombineStyleContents(const XMLNode& node, std::size_t contentBytes) {
  std::string combined;
  combined.reserve(contentBytes);
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    if (child->type() != XMLNode::Type::Data && child->type() != XMLNode::Type::CData) {
      continue;
    }
    if (auto value = child->value()) {
      combined += value.value();
    }
  }
  return combined;
}

/// Parse \p css into the stylesheet of \p style, and drop it if it exceeds the parsed-payload
/// budget.
void StoreStylesheet(SVGParserContext& context, EntityHandle style, std::string_view css,
                     components::StylesheetSourceMap sourceMap, std::size_t projectedSourceBytes) {
  using components::ParsedPayloadResourceBudget;
  auto& payloadBudget = style.registry()->ctx().get<ParsedPayloadResourceBudget>();
  auto& stylesheetComponent = components::GetOrCreateStylesheet(style);
  ParseStylesheetWithWarnings(context, stylesheetComponent, css, std::move(sourceMap));

  const auto& stats = stylesheetComponent.stylesheet.securityStats();
  const std::optional<std::size_t> retainedBytes =
      ParsedPayloadResourceBudget::estimateStylesheetBytes(
          projectedSourceBytes, stats.componentValues, stats.declarations, stats.rules,
          stylesheetComponent.selectorCacheBytes());
  if (retainedBytes.has_value() &&
      payloadBudget.reserve(style.entity(), *retainedBytes,
                            ParsedPayloadResourceBudget::Category::Stylesheet)) {
    return;
  }
  if (!retainedBytes.has_value()) {
    payloadBudget.recordRefusal(style.entity(), ParsedPayloadResourceBudget::Category::Stylesheet);
  }
  stylesheetComponent = stylesheetComponent.withoutContents();
  DropStylesheetOverBudget(context, style);
}

/// Parse the stylesheet of a \ref xml_style element.
std::optional<ParseDiagnostic> ParseStyleContents(SVGParserContext& context,
                                                  SVGStyleElement element, const XMLNode& node) {
  if (!element.isCssType()) {
    return std::nullopt;
  }
  ParseResult<ProjectedTextSize> measured = MeasureStyleContents(context, node);
  if (measured.hasError()) {
    return std::move(measured.error());
  }
  const EntityHandle style = element.unsafeEntityHandle();
  const std::size_t contentBytes = measured.result().contentBytes;
  std::size_t projectedSourceBytes = 0;
  if (!ReserveContentProjection(context, style, contentBytes, measured.result().chunkCount,
                                components::ParsedPayloadResourceBudget::Category::Stylesheet,
                                "Stylesheet content", &projectedSourceBytes) ||
      !AdmitStylesheetParse(context, style, contentBytes, projectedSourceBytes)) {
    return std::nullopt;
  }

  const std::string combined = CombineStyleContents(node, contentBytes);
  if (!combined.empty()) {
    StoreStylesheet(context, style, combined, components::ReadStylesheetPositions(node),
                    projectedSourceBytes);
  }
  return std::nullopt;
}

/**
 * Concatenate the direct text/CDATA children of a descriptive element (\ref xml_title, \ref
 * xml_desc, \ref xml_metadata) and store them on a \ref components::DescriptiveTextComponent so the
 * text can later be surfaced through the DOM. These elements are never rendered, so the text is
 * retained purely for accessibility and metadata tooling.
 *
 * @param element The descriptive element to capture text for.
 * @param node The XML node containing the text content.
 */
void ParseDescriptiveText(SVGParserContext& context, SVGElement element, const XMLNode& node) {
  const std::optional<ProjectedTextSize> size = MeasureProjectedText(element, node, false);
  if (!size) {
    return;
  }
  if (!ReserveContentProjection(context, element.unsafeEntityHandle(), size->contentBytes,
                                size->chunkCount,
                                components::ParsedPayloadResourceBudget::Category::ProjectedText,
                                "Descriptive content")) {
    return;
  }

  std::string combined;
  combined.reserve(size->contentBytes);
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == XMLNode::Type::Data || child->type() == XMLNode::Type::CData) {
      if (auto value = child->value()) {
        combined.append(value->data(), value->size());
      }
    }
  }

  if (!combined.empty()) {
    auto& component =
        element.unsafeEntityHandle().get_or_emplace<components::DescriptiveTextComponent>();
    component.text = RcString(combined);
  }
}

/// Parse the contents that only the parser projects, after the parse: the text of a `<title>`,
/// `<desc>` or `<metadata>` element.
void ParseDescriptiveContents(SVGParserContext& context, const SVGElement& element,
                              const XMLNode& node) {
  switch (element.type()) {
    case ElementType::Title:
    case ElementType::Desc:
    case ElementType::Metadata: ParseDescriptiveText(context, element, node); break;
    default: break;
  }
}

void ParseXmlNsAttribute(SVGParserContext& context, const XMLNode& node) {
  bool hasEmptyNamespacePrefix = false;

  for (const auto& attributeName : node.attributes()) {
    if (attributeName == "xmlns" || attributeName.namespacePrefix == "xmlns") {
      std::optional<RcString> value = node.getAttribute(attributeName);
      assert(value.has_value());

      if (value == "http://www.w3.org/2000/svg") {
        if (!hasEmptyNamespacePrefix && attributeName.namespacePrefix == "xmlns") {
          context.setNamespacePrefix(attributeName.name);
        } else if (attributeName == "xmlns") {
          hasEmptyNamespacePrefix = true;
          context.setNamespacePrefix("");
        }
      } else if (value == "http://www.w3.org/1999/xlink" || attributeName != "xmlns") {
        // INVARIANT: A prefixed declaration of another namespace gets no warning. It changes no SVG
        // semantics, because the XML tree keeps its elements and attributes.
      } else {
        SourceRange range = {FileOffset::Offset(0), FileOffset::Offset(0)};
        if (auto maybeRange = context.getAttributeLocation(node, attributeName)) {
          range = *maybeRange;
        }

        context.addWarning(ParseDiagnostic::Warning(
            RcString("Unexpected namespace '" + value.value() + "'"), range));
      }
    }
  }
}

/**
 * Report a namespace-qualified attribute that stays in the XML tree without an SVG
 * interpretation.
 *
 * @param context The parser context.
 * @param element The element that carries the attribute.
 * @param attributeName The attribute's qualified name.
 * @param reason The diagnostic text.
 */
void WarnRetainedAttribute(SVGParserContext& context, const SVGElement& element,
                           const XMLQualifiedNameRef& attributeName, std::string_view reason) {
  SourceRange range = {FileOffset::Offset(0), FileOffset::Offset(0)};
  if (auto maybeRange = context.getAttributeLocation(element, attributeName)) {
    range = *maybeRange;
  }

  context.addWarning(ParseDiagnostic::Warning(RcString(reason), range));
}

bool ShouldSkipForeignNamespaceAttribute(SVGParserContext& context, SVGElement element,
                                         const XMLNode& node,
                                         const XMLQualifiedNameRef& attributeName) {
  if (attributeName.namespacePrefix.empty() || attributeName.namespacePrefix == "xmlns") {
    return false;
  }
  const std::optional<RcString> namespaceUri = node.getNamespaceUri(attributeName.namespacePrefix);
  const bool isXLinkHref =
      namespaceUri == xml::components::kXLinkNamespaceUri && attributeName.name == "href";
  if (namespaceUri == xml::components::kSvgNamespaceUri || isXLinkHref) {
    return false;
  }
  if (!context.warningsEnabled()) {
    return true;
  }
  if (!namespaceUri.has_value() && attributeName.namespacePrefix != "xml") {
    // SPEC: Namespaces in XML 1.0, section 3 (Declaring Namespaces): the prefix `xml` is bound
    // without a declaration.
    WarnRetainedAttribute(context, element, attributeName,
                          "Retaining attribute '" + attributeName.toString() +
                              "' with undeclared namespace prefix '" +
                              std::string(attributeName.namespacePrefix) +
                              "' without SVG interpretation");
  }
  return true;
}

/// Parse each of \p node's attributes onto \p element. Attributes in a namespace other than SVG
/// or XLink stay in the XML tree, readable through \ref SVGElement::getAttribute, without an SVG
/// interpretation.
std::optional<ParseDiagnostic> ParseAttributeList(SVGParserContext& context, SVGElement element,
                                                  const XMLNode& node) {
  for (const XMLQualifiedNameRef& attributeName : node.attributes()) {
    if (ShouldSkipForeignNamespaceAttribute(context, element, node, attributeName)) {
      continue;
    }
    if (attributeName.namespacePrefix.empty() &&
        std::string_view(attributeName.name).starts_with("on")) {
      context.setHasScripts();
    }
    const RcString value = node.getAttribute(attributeName).value();

    AttributeParseContext attrContext;
    attrContext.warningSink = &context.warningSink();
    attrContext.userData = &context;
    attrContext.remapDiagnostic = [](void* userData, ParseDiagnostic&& err, std::string_view val) {
      auto* ctx = static_cast<SVGParserContext*>(userData);
      return ctx->fromSubparser(std::move(err), ctx->parserOriginFrom(val));
    };
    attrContext.attributeLocation =
        [](void* userData, const SVGElement& el,
           const XMLQualifiedNameRef& attrName) -> std::optional<SourceRange> {
      return static_cast<SVGParserContext*>(userData)->getAttributeLocation(el, attrName);
    };
    attrContext.disableUserAttributes = context.options().disableUserAttributes;
    if (auto error = ApplyLoadedElementAttribute(attrContext, element, attributeName, value)) {
      return error;
    }
  }

  return std::nullopt;
}

/// Parse the contents that the type of \p element gives a meaning, if any.
std::optional<ParseDiagnostic> ParseNodeContents(SVGParserContext& context,
                                                 const SVGElement& element, const XMLNode& node) {
  switch (element.type()) {
    case ElementType::Style:
      return ParseStyleContents(context, element.cast<SVGStyleElement>(), node);
    // INVARIANT: An `<a>` captures its direct text like a `<tspan>`. Outside text the captured
    // chunks have no effect, since the text layout only descends from a text root.
    case ElementType::A:
    case ElementType::Text:
    case ElementType::TextPath:
    case ElementType::TSpan: ParseTextContents(context, element, node); break;
    default: ParseDescriptiveContents(context, element, node); break;
  }
  return std::nullopt;
}

/// Parse the attributes, then the contents, of \p element.
ParseResult<SVGElement> ParseAttributes(SVGParserContext& context, SVGElement element,
                                        const XMLNode& node) {
  if (element.type() == ElementType::Script) {
    context.setHasScripts();
  }
  if (!ReserveAttributePayload(context, element.unsafeEntityHandle())) {
    return std::move(element);
  }
  if (auto error = ParseAttributeList(context, element, node)) {
    return std::move(error.value());
  }
  if (auto error = ParseNodeContents(context, element, node)) {
    return std::move(error.value());
  }
  return std::move(element);
}

/**
 * Parse the contents that only the parser projects, as \ref ParseDescriptiveContents does, and
 * report whether the document's content-projection budget refused them. Every refusal records a
 * rejection on the budget before anything is stored, so a changed rejection count is exact.
 *
 * @param context The parser context.
 * @param element The element.
 * @param node The element's XML node.
 * @return An error if the budget refused the contents.
 */
std::optional<ParseDiagnostic> ParseDescriptiveContentsWithinBudget(SVGParserContext& context,
                                                                    const SVGElement& element,
                                                                    const XMLNode& node) {
  const auto& budget =
      element.unsafeEntityHandle().registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::size_t rejectionsBefore = budget.securityStats().rejectedReservations;
  ParseDescriptiveContents(context, element, node);
  if (budget.securityStats().rejectedReservations == rejectionsBefore) {
    return std::nullopt;
  }
  return ParseDiagnostic::Error(
      "Descriptive content exceeds the document content-projection budget",
      node.getNodeLocation().value_or(SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)}));
}

/**
 * Parse an element that an incremental source edit has just built, as a full parse would: its
 * attributes, and the text of a `<title>`, `<desc>` or `<metadata>` element. The parser installs
 * this as \ref components::SVGDocumentContext::parseBuiltElement.
 *
 * @param options Options of the parse that built the document.
 * @param source Current document source.
 * @param element The built element.
 * @param node The element's XML node.
 * @return The first attribute error, or an error if the budget refuses the element's text.
 */
std::optional<ParseDiagnostic> ParseBuiltElement(const SVGParser::Options& options,
                                                 std::string_view source, const SVGElement& element,
                                                 const XMLNode& node) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SVGParserContext context(source, warnings, options);
  if (auto error = ParseAttributeList(context, element, node)) {
    return error;
  }
  return ParseDescriptiveContentsWithinBudget(context, element, node);
}

/**
 * Parse the contents of an element whose text a source edit has changed, as a full parse would:
 * the new text of a `<title>`, `<desc>` or `<metadata>` element replaces its old text. If the
 * document's content-projection budget rejects the new text, the element keeps its old text and
 * reservation, as projected `<text>` does, and the edit reports an error. The parser installs this
 * as \ref components::SVGDocumentContext::parseEditedElementContents.
 *
 * @param options Options of the parse that built the document.
 * @param source Current document source.
 * @param element The edited element.
 * @param node The element's XML node.
 * @return An error if the budget rejects the new text.
 */
std::optional<ParseDiagnostic> ParseEditedElementContents(const SVGParser::Options& options,
                                                          std::string_view source,
                                                          const SVGElement& element,
                                                          const XMLNode& node) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SVGParserContext context(source, warnings, options);
  const EntityHandle handle = element.unsafeEntityHandle();
  std::optional<components::DescriptiveTextComponent> previous;
  if (auto* component = handle.try_get<components::DescriptiveTextComponent>()) {
    previous = std::move(*component);
    handle.remove<components::DescriptiveTextComponent>();
  }

  std::optional<ParseDiagnostic> error =
      ParseDescriptiveContentsWithinBudget(context, element, node);
  // INVARIANT: Restore the old text after a refusal. A refused reservation leaves the old one in
  // place, and the two must match.
  if (error.has_value() && previous.has_value()) {
    handle.emplace_or_replace<components::DescriptiveTextComponent>(std::move(*previous));
  }
  return error;
}

}  // namespace

class SVGParserImpl {
private:
  SVGParserContext& context_;
  std::optional<SVGDocument> document_;
  SVGDocumentHandle documentState_;
  SVGDocument::Settings settings_;
  std::size_t nextStylesheetOrder_ = 0;
  bool keepWhitespaceDataNodes_ = false;
  static constexpr std::size_t kTotalVisitedNodesMultiplier = 3;

public:
  void setKeepWhitespaceDataNodes(bool keep) { keepWhitespaceDataNodes_ = keep; }

private:
  static std::size_t SaturatingMul(std::size_t value, std::size_t multiplier) {
    if (multiplier == 0) {
      return 0;
    }
    if (value > std::numeric_limits<std::size_t>::max() / multiplier) {
      return std::numeric_limits<std::size_t>::max();
    }
    return value * multiplier;
  }

  std::size_t visitedTreeNodes_ = 0;
  std::size_t totalVisitedNodes_ = 0;

  /// An element whose children are being converted, or the document root.
  struct OpenElement {
    std::optional<SVGElement> element;  ///< Not set for the document root.
    std::optional<XMLNode> child;       ///< The next child, or the one that is being converted.
    /// Whether this element is in a retained foreign-namespace subtree, whose top has already
    /// reported the unsupported-namespace warning.
    bool inForeignSubtree = false;
  };

  /// The elements that are being converted, from the document root to the innermost one. This list
  /// is on the heap, so the stack that the conversion needs does not depend on the tree depth.
  std::vector<OpenElement> openElements_;

public:
  explicit SVGParserImpl(SVGParserContext& context, std::shared_ptr<Registry> sharedRegistry,
                         SVGDocument::Settings settings)
      : context_(context),
        documentState_(std::make_shared<DocumentState>(std::move(sharedRegistry))),
        settings_(std::move(settings)) {
    Registry& registry = documentState_->registry();
    if (!settings_.resourceFamilyBudget) {
      settings_.resourceFamilyBudget = std::make_shared<components::DocumentResourceFamilyBudget>(
          components::DocumentResourceFamilyBudget::Limits{
              .parsedPayloadBytes = context.options().maximumParsedPayloadSize,
          });
    }
    if (!registry.ctx().contains<components::DocumentResourceFamilyContext>()) {
      registry.ctx().emplace<components::DocumentResourceFamilyContext>(
          settings_.resourceFamilyBudget);
    }
    if (!registry.ctx().contains<components::ParsedPayloadResourceBudget>()) {
      registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
          components::ParsedPayloadResourceBudget::Limits{
              .maximumRetainedBytes = context.options().maximumParsedPayloadSize,
          },
          settings_.resourceFamilyBudget);
    }
  }

  /// Return the document after all nodes were read, if there is one.
  std::optional<SVGDocument> finishDocument() {
    // INVARIANT: Do not divide the budget for parsed values before all nodes are read. The parser
    // gives it to the first elements itself, and each division visits all elements.
    documentState_->setFinishChange(&SVGDocument::divideParsedPayloadBudget);
    return document_;
  }

  /**
   * Create the SVG element matching \p tagName on \p node, or an unknown element if no enabled
   * type matches, and parse its attributes and contents.
   *
   * @param tagName Qualified tag name to match against the known element types.
   * @param node XML node to create the element on.
   * @param isSvgNamespace Whether the tag name's prefix resolves to the SVG namespace. Resolved
   *   once by the caller rather than once per candidate type, since it is the same answer for
   *   every candidate.
   */
  ParseResult<SVGElement> createElement(const XMLQualifiedNameRef& tagName, const XMLNode& node,
                                        bool isSvgNamespace) {
    if (isSvgNamespace) {
      if (const svg::details::ElementCreator create = svg::details::ElementFactory::FindCreator(
              std::string_view(tagName.name), context_.options().enableExperimental)) {
        return ParseAttributes(context_, create(node.entityHandle()), node);
      }
    }

    auto element = svg::details::ElementFactory::CreateUnknownOn(node.entityHandle(), tagName);
    node.entityHandle().get<components::ElementTypeComponent>().setInSvgNamespace(isSvgNamespace);
    return ParseAttributes(context_, element, node);
  }

  /**
   * Resolve whether \p child is in the SVG namespace, reporting the unsupported-namespace
   * warning once at the top of a retained foreign subtree rather than once per descendant.
   *
   * @param child XML node being converted.
   * @param name Qualified tag name of \p child, already read by the caller.
   * @param parent The open element that contains \p child. Foreign content is the expected content
   *   of a `foreignObject`, so it is retained there without a warning.
   * @return True when the tag name's prefix resolves to the SVG namespace.
   */
  bool resolveSvgNamespace(const XMLNode& child, const XMLQualifiedNameRef& name,
                           const OpenElement& parent) {
    const std::optional<RcString> maybeUri = child.getNamespaceUri(name.namespacePrefix);
    const bool isSvgNamespace = maybeUri == "http://www.w3.org/2000/svg";
    if (isSvgNamespace || parent.inForeignSubtree ||
        parent.element->type() == ElementType::ForeignObject) {
      return isSvgNamespace;
    }

    std::string message = "Retaining element <";
    message += name.toString();
    message += "> with an unsupported namespace as unknown. Expected '";
    message += context_.namespacePrefix();
    message += "', found '";
    message += name.namespacePrefix;
    message.push_back('\'');
    const FileOffset offset = child.sourceStartOffset().value_or(FileOffset::Offset(0));
    context_.addWarning(ParseDiagnostic::Warning(
        RcString(message), context_.documentSourceRange(SourceRange{offset, offset})));
    return false;
  }

  ParseDiagnostic makeNodeError(std::string reason, const XMLNode& node,
                                DiagnosticKind kind = DiagnosticKind::General) const {
    ParseDiagnostic err;
    err.reason = std::move(reason);
    err.kind = kind;
    if (auto sourceOffset = node.sourceStartOffset()) {
      err.range = context_.documentSourceRange(SourceRange{*sourceOffset, *sourceOffset});
    }
    return err;
  }

  std::optional<ParseDiagnostic> validateRootSvgNamespace(XMLNode& child,
                                                          const XMLQualifiedNameRef& name) {
    std::optional<RcString> maybeUri = child.getNamespaceUri(name.namespacePrefix);
    if (maybeUri == "http://www.w3.org/2000/svg") {
      return std::nullopt;
    }
    if (context_.options().parseAsInlineSVG && !maybeUri.has_value()) {
      child.setAttribute("xmlns", "http://www.w3.org/2000/svg");
      return std::nullopt;
    }

    std::string message = "<";
    message += name.toString();
    message += "> has an ";
    if (maybeUri) {
      message += "unexpected namespace URI '";
      message += std::string_view(maybeUri.value());
      message += "'. ";
    } else {
      message += "empty namespace URI. ";
    }
    message += "Expected 'http://www.w3.org/2000/svg'";
    return makeNodeError(std::move(message), child);
  }

  static bool HasActiveStylesheetRel(std::string_view rel) {
    bool hasStylesheet = false;
    for (std::string_view token : StringUtils::SplitAsciiWhitespace(rel)) {
      const RcString tokenStr(token);
      if (tokenStr.equalsLowercase("alternate")) {
        return false;
      }
      if (tokenStr.equalsLowercase("stylesheet")) {
        hasStylesheet = true;
      }
    }
    return hasStylesheet;
  }

  static void TryAttachHtmlLinkStylesheet(const XMLNode& child, const XMLQualifiedNameRef& name) {
    if (name.name != "link" ||
        child.getNamespaceUri(name.namespacePrefix) != "http://www.w3.org/1999/xhtml") {
      return;
    }
    const std::optional<RcString> rel = child.getAttribute("rel");
    const std::optional<RcString> href = child.getAttribute("href");
    if (!rel || !href || href->empty() || !HasActiveStylesheetRel(*rel)) {
      return;
    }
    const std::optional<RcString> type = child.getAttribute("type");
    if (type && !type->empty() && !type->equalsIgnoreCase("text/css")) {
      return;
    }
    const components::ExternalStylesheetSpec spec{
        .href = *href,
        .type = type.value_or(RcString()),
        .media = child.getAttribute("media").value_or(RcString()),
    };
    components::AttachExternalStylesheet(child.entityHandle(), spec,
                                         child.sourceStartOffset().value_or(FileOffset::Offset(0)));
  }

  /// Convert \p child, an element below the root `<svg>`, and open it to convert its children.
  std::optional<ParseDiagnostic> openChildElement(XMLNode& child, const XMLQualifiedNameRef& name) {
    assert(document_.has_value());
    const OpenElement& parent = openElements_.back();

    // INVARIANT: Keep elements of other namespaces in the tree as unknown elements. Readers of the
    // whole tree need them, and their children in the SVG namespace still project.
    const bool isSvgNamespace = resolveSvgNamespace(child, name, parent);
    const bool inForeignSubtree = parent.inForeignSubtree || !isSvgNamespace;

    auto maybeNewElement = createElement(child.tagName(), child, isSvgNamespace);
    if (maybeNewElement.hasError()) {
      return std::move(maybeNewElement.error());
    }
    if (!isSvgNamespace) {
      TryAttachHtmlLinkStylesheet(child, name);
    }

    openElements_.push_back(
        OpenElement{maybeNewElement.result(), child.firstChild(), inForeignSubtree});
    return std::nullopt;
  }

  /// Convert \p child, an element at the document root, and open it to convert its children.
  std::optional<ParseDiagnostic> openRootSvgElement(XMLNode& child,
                                                    const XMLQualifiedNameRef& name) {
    if (name.name != "svg" || document_) {
      return makeNodeError(
          "Unexpected element <" + name.toString() + "> at root, first element must be <svg>",
          child);
    }

    ParseXmlNsAttribute(context_, child);
    if (auto err = validateRootSvgNamespace(child, name)) {
      return err;
    }

    document_ = SVGDocument(documentState_, std::move(settings_), child.entityHandle());
    auto& documentContext = documentState_->registry().ctx().get<components::SVGDocumentContext>();
    documentContext.maximumContentProjectionChunks =
        context_.options().maximumContentProjectionChunks;
    documentContext.experimentalElementsEnabled = context_.options().enableExperimental;
    documentContext.parseBuiltElement = [options = context_.options()](std::string_view source,
                                                                       const SVGElement& element,
                                                                       const XMLNode& node) {
      return ParseBuiltElement(options, source, element, node);
    };
    documentContext.parseEditedElementContents =
        [options = context_.options()](std::string_view source, const SVGElement& element,
                                       const XMLNode& node) {
          return ParseEditedElementContents(options, source, element, node);
        };

    auto maybeSvgElement = ParseAttributes(context_, document_->svgElement(), child);
    if (maybeSvgElement.hasError()) {
      return std::move(maybeSvgElement.error());
    }

    openElements_.push_back(OpenElement{maybeSvgElement.result(), child.firstChild()});
    return std::nullopt;
  }

  bool tryAttachPrologXmlStylesheet(bool allowXmlStylesheet, const XMLNode& child) {
    if (!allowXmlStylesheet || child.type() != XMLNode::Type::ProcessingInstruction ||
        child.tagName().name != "xml-stylesheet") {
      return false;
    }
    const auto spec =
        components::ParseXmlStylesheetPseudoAttributes(child.value().value_or(RcString()));
    if (!spec) {
      return false;
    }
    const FileOffset orderOffset =
        child.sourceStartOffset().value_or(FileOffset::Offset(nextStylesheetOrder_++));
    components::AttachExternalStylesheet(child.entityHandle(), *spec, orderOffset);
    if (spec->isRefused) {
      context_.addWarning(ParseDiagnostic::Warning(
          "Too many pseudo-attributes in <?xml-stylesheet?>; it is ignored", orderOffset));
    }
    return true;
  }

  std::optional<ParseDiagnostic> handleNonElementChild(const std::optional<SVGElement>& element,
                                                       XMLNode& node) {
    if (tryAttachPrologXmlStylesheet(!document_, node)) {
      return std::nullopt;
    }
    const bool preserveWhitespace =
        keepWhitespaceDataNodes_ ||
        (element.has_value() && ElementPreservesWhitespaceChildren(*element));
    if (!ShouldKeepNonElementNode(element, node, preserveWhitespace)) {
      node.removeForProjection();
      return std::nullopt;
    }
    if (!IsWhitespaceDataNode(node)) {
      if (visitedTreeNodes_ >= context_.options().maximumTreeNodes) {
        return makeNodeError("Maximum SVG conversion tree-node count exceeded", node,
                             DiagnosticKind::NodeLimit);
      }
      ++visitedTreeNodes_;
    }
    return std::nullopt;
  }

  /// Convert \p child, an element, and open it to convert its children.
  std::optional<ParseDiagnostic> openElement(XMLNode& child) {
    if (visitedTreeNodes_ >= context_.options().maximumTreeNodes) {
      return makeNodeError("Maximum SVG conversion tree-node count exceeded", child,
                           DiagnosticKind::NodeLimit);
    }
    ++visitedTreeNodes_;

    const std::size_t childDepth = openElements_.size();
    if (childDepth > context_.options().maximumTreeDepth) {
      return makeNodeError("Maximum SVG conversion element depth exceeded", child,
                           DiagnosticKind::DepthLimit);
    }

    const XMLQualifiedNameRef name = child.tagName();
    return openElements_.back().element ? openChildElement(child, name)
                                        : openRootSvgElement(child, name);
  }

  /// Convert the XML tree below \p root, the document root, into SVG elements.
  std::optional<ParseDiagnostic> convertTree(const XMLNode& root) {
    const std::size_t maxTotalVisitedNodes =
        SaturatingMul(context_.options().maximumTreeNodes, kTotalVisitedNodesMultiplier);
    openElements_.push_back(OpenElement{std::nullopt, root.firstChild()});
    while (!openElements_.empty()) {
      OpenElement& current = openElements_.back();
      if (!current.child) {
        openElements_.pop_back();
        if (!openElements_.empty()) {
          std::optional<XMLNode>& converted = openElements_.back().child;
          converted = converted->nextSibling();
        }
        continue;
      }

      XMLNode child = *current.child;
      if (totalVisitedNodes_ >= maxTotalVisitedNodes) {
        return makeNodeError("Maximum SVG conversion tree-node count exceeded", child,
                             DiagnosticKind::NodeLimit);
      }
      ++totalVisitedNodes_;

      std::optional<ParseDiagnostic> error;
      if (child.type() == XMLNode::Type::Element) {
        error = openElement(child);
      } else {
        current.child = child.nextSibling();
        error = handleNonElementChild(current.element, child);
      }
      if (error) {
        return error;
      }
    }

    return std::nullopt;
  }
};

namespace {

#ifdef DONNER_LOTTIE_ENABLED
class BuiltInLottieImageInstance final : public components::LottieImageInstance {
public:
  explicit BuiltInLottieImageInstance(lottie::Animation animation)
      : animation_(std::move(animation)) {}

  Vector2d size() const override { return animation_.size(); }
  double durationSeconds() const override { return animation_.durationSeconds(); }
  double frameRate() const override { return animation_.frameRate(); }
  double inPoint() const override { return animation_.inPoint(); }
  double outPoint() const override { return animation_.outPoint(); }

  double frameAtTime(double seconds) const override {
    lottie::Player player(animation_);
    return player.frameAtTime(seconds);
  }

  std::optional<double> nextFrameTime(double seconds) const override {
    lottie::Player player(animation_);
    return player.nextFrameTime(seconds);
  }

  std::size_t retainedBytes() const override { return animation_.retainedBytes(); }

  bool render(RendererInterface& renderer, const Box2d& targetRect, double seconds) const override {
    lottie::Player player(animation_);
    player.setTimeSeconds(seconds);
    return player.render(renderer, targetRect);
  }

private:
  lottie::Animation animation_;
};

void InstallBuiltInLottieParser(Registry& registry) {
  auto& resources = registry.ctx().get<components::ResourceManagerContext>();
  resources.setLottieParseCallback([](std::span<const std::uint8_t> bytes,
                                      std::size_t maxRetainedBytes,
                                      ParseWarningSink& warnings) -> components::LottieParseResult {
    lottie::LottieLimits limits;
    limits.maxInputBytes = std::min(limits.maxInputBytes, maxRetainedBytes);
    limits.maxUncompressedBytes = std::min(limits.maxUncompressedBytes, maxRetainedBytes);
    limits.maxTotalImageBytes = std::min(limits.maxTotalImageBytes, maxRetainedBytes);
    auto parsed = lottie::Animation::FromBytes(bytes, limits);
    if (const auto* err = std::get_if<lottie::LottieError>(&parsed)) {
      warnings.add(ParseDiagnostic::Error(RcString(err->message), FileOffset::Offset(0)));
      return {.animation = nullptr,
              .refusedByLimit = err->code == lottie::LottieError::Code::InputTooLarge ||
                                err->code == lottie::LottieError::Code::LimitExceeded};
    }
    return {.animation = std::make_shared<BuiltInLottieImageInstance>(
                std::get<lottie::Animation>(std::move(parsed)))};
  });
  resources.markLottieParseCallbackBuiltIn();
}
#endif

SVGDocument::Settings PrepareDocumentSettings(const SVGParser::Options& options,
                                              SVGDocument::Settings settings) {
  if (!settings.resourceFamilyBudget) {
    settings.resourceFamilyBudget = std::make_shared<components::DocumentResourceFamilyBudget>(
        components::DocumentResourceFamilyBudget::Limits{
            .parsedPayloadBytes = options.maximumParsedPayloadSize,
        });
  }
  if (settings.svgParseCallback) {
    return settings;
  }

  const std::shared_ptr<components::DocumentResourceFamilyBudget> resourceFamily =
      settings.resourceFamilyBudget;
  SVGParser::Options subOptions = options;
  // INVARIANT: An image is an independent document, so it needs its own namespace declaration even
  // if the parent was parsed inline.
  subOptions.parseAsInlineSVG = false;
  settings.svgParseCallback = [resourceFamily, subOptions](
                                  const std::vector<uint8_t>& svgContent,
                                  ParseWarningSink& warnings) -> std::optional<SVGDocumentHandle> {
    SVGDocument::Settings subSettings;
    subSettings.processingMode = ProcessingMode::SecureStatic;
    subSettings.resourceFamilyBudget = resourceFamily;

    const std::string_view subSource(reinterpret_cast<const char*>(svgContent.data()),
                                     svgContent.size());
    auto result = SVGParser::ParseSVG(subSource, warnings, subOptions, std::move(subSettings));
    if (result.hasError()) {
      if (IsLimit(result.error().kind)) {
        components::ResourceManagerContext::NoteLimitInSvgParseCallback();
      }
      warnings.add(ParseDiagnostic(result.error()));
      return std::nullopt;
    }
    SVGDocumentHandle document = result.result().handle();
#if DONNER_THREADING_ENABLED
    // INVARIANT: Always use the concurrent mode. The parent can change its mode after its images
    // load, and then any thread with access to the parent uses them.
    document->setThreadingMode(ThreadingMode::ConcurrentDom);
#endif
    return document;
  };
  return settings;
}

/// Run the scripts of a document that was just parsed, if they are enabled.
void RunScripts(SVGDocument& document, const SVGParserContext& context,
                ProcessingMode processingMode, ParseWarningSink& warningSink) {
  // SPEC: SVG Integration, section 2: images never run scripts, also those that an application
  // parses itself.
  if (context.hasScripts() && context.options().runScripts &&
      processingMode == ProcessingMode::DynamicInteractive &&
      !components::ResourceManagerContext::IsInSvgParseCallback()) {
    script::RunDocumentScripts(
        document, context.options().scriptLimits,
        [&context](SourceRange range) { return context.documentSourceRange(range); }, warningSink);
  }
}

/// The ids assigned while parsing are part of the new document, not edits of it: clear the
/// record of them, so that a compositor that adopts the document with its cached content (a
/// structural remap after a reparse) sees only the edits made after this point.
void ForgetParsedIdEdits(Registry& registry) {
  if (auto* state = registry.ctx().find<components::RenderTreeState>()) {
    state->clearChangedIds();
  }
}

/// Parses \p source, which can be compressed or in UTF-16. \p effectiveSource is then the UTF-8
/// text that the offsets in the result refer to. It is part of \p source, \p decompressedData or
/// \p utf8Source.
ParseResult<xml::XMLDocument> ParseXmlDocument(std::string_view source,
                                               ParseWarningSink& warningSink,
                                               const SVGParser::Options& options,
                                               std::vector<uint8_t>& decompressedData,
                                               std::string& utf8Source,
                                               std::string_view& effectiveSource) {
  xml::XMLParser::Options xmlOptions;
  xmlOptions.parseComments = true;
  xmlOptions.parseDoctype = true;
  xmlOptions.parseCustomEntities = true;
  xmlOptions.parseProcessingInstructions = true;
  xmlOptions.trackSourceOffsets = true;
  xmlOptions.maximumInputSize = options.maximumInputSize;
  xmlOptions.maxElements = options.maximumTreeNodes;
  xmlOptions.maxNestingDepth = static_cast<int>(std::min(
      options.maximumTreeDepth, static_cast<std::size_t>(std::numeric_limits<int>::max())));

  effectiveSource = source;
  if (source.size() >= 2 && static_cast<unsigned char>(source[0]) == 0x1F &&
      static_cast<unsigned char>(source[1]) == 0x8B) {
    auto maybeDecompressedData = Decompress::Gzip(source, options.maximumInputSize);
    if (maybeDecompressedData.hasError()) {
      return std::move(maybeDecompressedData.error());
    }
    decompressedData = std::move(maybeDecompressedData.result());
    effectiveSource =
        std::string_view(reinterpret_cast<char*>(decompressedData.data()), decompressedData.size());
  }

  // INVARIANT: Convert UTF-16 here and not in the XML parser. The offsets of the nodes refer to the
  // UTF-8 text, and the caller counts the lines of warnings in it.
  if (const xml::XMLSourceEncoding encoding = xml::XMLParser::DetectEncoding(effectiveSource);
      encoding != xml::XMLSourceEncoding::Utf8) {
    auto maybeUtf8 = xml::XMLParser::TranscodeToUtf8(effectiveSource, options.maximumInputSize);
    if (maybeUtf8.hasError()) {
      return std::move(maybeUtf8.error());
    }
    if (maybeUtf8.result().has_value()) {
      utf8Source = std::move(*maybeUtf8.result());
      effectiveSource = utf8Source;
      xmlOptions.decodedFrom = encoding;
    }
  }

  auto maybeDocument = xml::XMLParser::Parse(effectiveSource, warningSink, xmlOptions);
  if (maybeDocument.hasError()) {
    return std::move(maybeDocument.error());
  }
  xml::XMLDocument document(maybeDocument.result());
  document.setSourceEditTreeLimits(options.maximumTreeNodes, options.maximumTreeDepth);
  return document;
}

}  // namespace

ParseResult<SVGDocument> SVGParser::ParseSVG(std::string_view source, ParseWarningSink& warningSink,
                                             SVGParser::Options options,
                                             SVGDocument::Settings settings) noexcept {
  if (source.size() > options.maximumInputSize) {
    return ParseDiagnostic::Error("SVG source exceeds maximum input size", FileOffset::Offset(0),
                                  DiagnosticKind::SourceSizeLimit);
  }

  const bool usesBuiltInImageParser = !settings.svgParseCallback;
  settings = PrepareDocumentSettings(options, std::move(settings));
  const ProcessingMode processingMode = settings.processingMode;
  std::vector<uint8_t> decompressedData;
  std::string utf8Source;
  std::string_view effectiveSource = source;
  auto maybeXmlDocument =
      ParseXmlDocument(source, warningSink, options, decompressedData, utf8Source, effectiveSource);
  if (maybeXmlDocument.hasError()) {
    return std::move(maybeXmlDocument.error());
  }
  xml::XMLDocument xmlDocument(maybeXmlDocument.result());
  SVGParserContext context(effectiveSource, warningSink, options);
  SVGParserImpl parser(context, xmlDocument.sharedRegistry(), std::move(settings));
  if (auto error = parser.convertTree(xmlDocument.root())) {
    return std::move(error.value());
  }

  if (auto maybeDocument = parser.finishDocument()) {
    Registry& registry = *xmlDocument.sharedRegistry();
    ForgetParsedIdEdits(registry);
    if (usesBuiltInImageParser) {
      registry.ctx().get<components::ResourceManagerContext>().markSvgParseCallbackBuiltIn();
    }
#ifdef DONNER_LOTTIE_ENABLED
    InstallBuiltInLottieParser(registry);
#endif
    RunScripts(*maybeDocument, context, processingMode, warningSink);
    return std::move(maybeDocument.value());
  } else {
    ParseDiagnostic err;
    err.reason = "No SVG element found in document";
    err.range.start = FileOffset::Offset(0);
    return err;
  }
}

ParseResult<SVGDocument> SVGParser::ParseXMLDocument(xml::XMLDocument&& xmlDocument,
                                                     ParseWarningSink& warningSink,
                                                     SVGParser::Options options,
                                                     SVGDocument::Settings settings) noexcept {
  const bool usesBuiltInImageParser = !settings.svgParseCallback;
  settings = PrepareDocumentSettings(options, std::move(settings));
  xmlDocument.setSourceEditTreeLimits(options.maximumTreeNodes, options.maximumTreeDepth);
  const ProcessingMode processingMode = settings.processingMode;
  SVGParserContext context(std::string_view(), warningSink, options);
  SVGParserImpl parser(context, xmlDocument.sharedRegistry(), std::move(settings));
  parser.setKeepWhitespaceDataNodes(true);
  if (auto error = parser.convertTree(xmlDocument.root())) {
    return std::move(error.value());
  }

  if (auto maybeDocument = parser.finishDocument()) {
    Registry& registry = *xmlDocument.sharedRegistry();
    ForgetParsedIdEdits(registry);
    if (usesBuiltInImageParser) {
      registry.ctx().get<components::ResourceManagerContext>().markSvgParseCallbackBuiltIn();
    }
#ifdef DONNER_LOTTIE_ENABLED
    InstallBuiltInLottieParser(registry);
#endif
    RunScripts(*maybeDocument, context, processingMode, warningSink);
    return std::move(maybeDocument.value());
  } else {
    ParseDiagnostic err;
    err.reason = "No SVG element found in document";
    err.range.start = FileOffset::Offset(0);
    return err;
  }
}

}  // namespace donner::svg::parser
