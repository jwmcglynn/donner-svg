#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "donner/base/SmallString.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/components/XMLValueComponent.h"
#include "donner/base/xml/internal/XMLWriterEntity.h"

namespace donner::xml {
namespace {

using donner::components::AttributesComponent;
using donner::components::TreeComponent;

bool IsContinuationByte(char ch) {
  return (static_cast<unsigned char>(ch) & 0xC0) == 0x80;
}

bool DecodeUtf8TwoByte(std::string_view text, std::size_t& pos, std::uint32_t& out) {
  if (pos + 1 >= text.size() || !IsContinuationByte(text[pos + 1])) {
    return false;
  }
  const auto b0 = static_cast<unsigned char>(text[pos]);
  const auto b1 = static_cast<unsigned char>(text[pos + 1]);
  const std::uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
  if (cp < 0x80) {
    return false;
  }
  out = cp;
  pos += 2;
  return true;
}

bool DecodeUtf8ThreeByte(std::string_view text, std::size_t& pos, std::uint32_t& out) {
  if (pos + 2 >= text.size() || !IsContinuationByte(text[pos + 1]) ||
      !IsContinuationByte(text[pos + 2])) {
    return false;
  }
  const auto b0 = static_cast<unsigned char>(text[pos]);
  const auto b1 = static_cast<unsigned char>(text[pos + 1]);
  const auto b2 = static_cast<unsigned char>(text[pos + 2]);
  const std::uint32_t cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
  if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
    return false;
  }
  out = cp;
  pos += 3;
  return true;
}

bool DecodeUtf8FourByte(std::string_view text, std::size_t& pos, std::uint32_t& out) {
  if (pos + 3 >= text.size() || !IsContinuationByte(text[pos + 1]) ||
      !IsContinuationByte(text[pos + 2]) || !IsContinuationByte(text[pos + 3])) {
    return false;
  }
  const auto b0 = static_cast<unsigned char>(text[pos]);
  const auto b1 = static_cast<unsigned char>(text[pos + 1]);
  const auto b2 = static_cast<unsigned char>(text[pos + 2]);
  const auto b3 = static_cast<unsigned char>(text[pos + 3]);
  const std::uint32_t cp =
      ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
  if (cp < 0x10000 || cp > 0x10FFFF) {
    return false;
  }
  out = cp;
  pos += 4;
  return true;
}

bool DecodeUtf8Scalar(std::string_view text, std::size_t& pos, std::uint32_t& out) {
  const auto b0 = static_cast<unsigned char>(text[pos]);
  if (b0 < 0x80) {
    out = b0;
    ++pos;
    return true;
  }
  if ((b0 & 0xE0) == 0xC0) {
    return DecodeUtf8TwoByte(text, pos, out);
  }
  if ((b0 & 0xF0) == 0xE0) {
    return DecodeUtf8ThreeByte(text, pos, out);
  }
  if ((b0 & 0xF8) == 0xF0) {
    return DecodeUtf8FourByte(text, pos, out);
  }
  return false;
}

bool IsAsciiNameStart(std::uint32_t cp) {
  return (cp >= 'A' && cp <= 'Z') || cp == '_' || (cp >= 'a' && cp <= 'z');
}

bool IsNameStartChar(std::uint32_t cp) {
  if (IsAsciiNameStart(cp)) {
    return true;
  }
  static constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 12> kRanges = {{
      {0xC0, 0xD6},
      {0xD8, 0xF6},
      {0xF8, 0x2FF},
      {0x370, 0x37D},
      {0x37F, 0x1FFF},
      {0x200C, 0x200D},
      {0x2070, 0x218F},
      {0x2C00, 0x2FEF},
      {0x3001, 0xD7FF},
      {0xF900, 0xFDCF},
      {0xFDF0, 0xFFFD},
      {0x10000, 0xEFFFF},
  }};
  for (const auto& [lo, hi] : kRanges) {
    if (cp >= lo && cp <= hi) {
      return true;
    }
  }
  return false;
}

bool IsNameChar(std::uint32_t cp) {
  return IsNameStartChar(cp) || cp == '-' || cp == '.' || (cp >= '0' && cp <= '9') || cp == 0xB7 ||
         (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x203F && cp <= 0x2040);
}

bool HasOnlyValidXmlCharacters(std::string_view text) {
  std::size_t pos = 0;
  while (pos < text.size()) {
    std::uint32_t cp = 0;
    if (!DecodeUtf8Scalar(text, pos, cp) || !IsValidXmlCharacter(cp)) {
      return false;
    }
  }
  return true;
}

bool IsReservedXmlPiTarget(std::string_view target) {
  if (target.size() != 3) {
    return false;
  }
  const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; };
  return lower(target[0]) == 'x' && lower(target[1]) == 'm' && lower(target[2]) == 'l';
}

/// A name split at its colon. The colon can also be inside of the stored local name.
struct NameParts {
  std::optional<std::string_view> prefix;  ///< Namespace prefix, or `std::nullopt` without one.
  std::string_view localName;              ///< Name without the prefix.
};

/// Split \p name. The result refers to the strings of \p name.
NameParts SplitName(const XMLQualifiedNameRef& name UTILS_LIFETIME_BOUND) {
  const std::string_view local = name.name;
  if (!name.namespacePrefix.empty()) {
    return {.prefix = std::string_view(name.namespacePrefix), .localName = local};
  }
  const std::size_t colon = local.find(':');
  if (colon == std::string_view::npos) {
    return {.prefix = std::nullopt, .localName = local};
  }
  return {.prefix = local.substr(0, colon), .localName = local.substr(colon + 1)};
}

std::optional<WriteError> ValidateQualifiedName(const XMLQualifiedNameRef& name,
                                                std::string_view label) {
  const NameParts parts = SplitName(name);
  if (parts.prefix.has_value() && !internal::IsValidXmlNCName(*parts.prefix)) {
    return WriteError{
        WriteErrorType::InvalidName,
        RcString(std::string("Invalid XML namespace prefix on ") + std::string(label))};
  }
  if (!internal::IsValidXmlNCName(parts.localName)) {
    return WriteError{WriteErrorType::InvalidName,
                      RcString(std::string("Invalid XML name on ") + std::string(label))};
  }
  return std::nullopt;
}

void AppendQualifiedName(std::string& out, const XMLQualifiedNameRef& name) {
  if (!name.namespacePrefix.empty()) {
    out.append(name.namespacePrefix);
    out.push_back(':');
  }
  out.append(name.name);
}

std::string_view EntityValue(const Registry& registry, Entity entity) {
  const auto* value = registry.try_get<components::XMLValueComponent>(entity);
  return value != nullptr ? std::string_view(value->value) : std::string_view();
}

XMLNodeType EntityNodeType(const Registry& registry, Entity entity) {
  const auto* kind = registry.try_get<components::XMLNodeTypeComponent>(entity);
  return kind != nullptr ? kind->type() : XMLNodeType::Element;
}

std::optional<WriteError> AppendAttributes(const Registry& registry, Entity entity,
                                           std::string& out) {
  const auto* attrs = registry.try_get<AttributesComponent>(entity);
  if (attrs == nullptr) {
    return std::nullopt;
  }
  for (const XMLQualifiedNameRef& attrName : attrs->attributes()) {
    if (std::optional<WriteError> err = ValidateQualifiedName(attrName, "attribute")) {
      return err;
    }
    const std::optional<RcString> value = attrs->getAttribute(attrName);
    if (!value.has_value()) {
      continue;
    }
    const std::optional<RcString> escaped = EscapeAttributeValue(*value, '"');
    if (!escaped.has_value()) {
      return WriteError{WriteErrorType::InvalidCharacter,
                        RcString("Attribute value contains characters forbidden in XML")};
    }
    out.push_back(' ');
    AppendQualifiedName(out, attrName);
    out.append("=\"");
    out.append(*escaped);
    out.push_back('"');
  }
  return std::nullopt;
}

std::optional<WriteError> AppendTextData(std::string_view value, std::string& out) {
  const std::optional<RcString> escaped = EscapeTextContent(value);
  if (!escaped.has_value()) {
    return WriteError{WriteErrorType::InvalidCharacter,
                      RcString("Text content contains characters forbidden in XML")};
  }
  const std::string_view escapedView(*escaped);
  for (std::size_t i = 0; i < escapedView.size(); ++i) {
    if (escapedView[i] == '\r' && (i + 1 >= escapedView.size() || escapedView[i + 1] != '\n')) {
      out.append("&#13;");
    } else {
      out.push_back(escapedView[i]);
    }
  }
  return std::nullopt;
}

std::optional<WriteError> WriteCData(std::string_view val, std::string& out) {
  if (!HasOnlyValidXmlCharacters(val)) {
    return WriteError{WriteErrorType::InvalidCharacter,
                      RcString("CDATA contains characters forbidden in XML")};
  }
  if (val.find("]]>") != std::string_view::npos) {  // NOLINT(banned_patterns: xml-scan xml-writer)
    return WriteError{WriteErrorType::InvalidCData, RcString("CDATA contains ']]>'")};
  }
  out.append("<![CDATA[");
  out.append(val);
  out.append("]]>");
  return std::nullopt;
}

std::optional<WriteError> WriteComment(std::string_view val, std::string& out) {
  if (!HasOnlyValidXmlCharacters(val)) {
    return WriteError{WriteErrorType::InvalidCharacter,
                      RcString("Comment contains characters forbidden in XML")};
  }
  if (val.find("--") != std::string_view::npos || (!val.empty() && val.back() == '-')) {
    return WriteError{WriteErrorType::InvalidComment,
                      RcString("Comment contains '--' or ends with '-'")};
  }
  out.append("<!--");
  out.append(val);
  out.append("-->");
  return std::nullopt;
}

std::optional<WriteError> WriteProcessingInstruction(const Registry& registry, Entity entity,
                                                     std::string_view val, std::string& out) {
  const XMLQualifiedName& target = registry.get<TreeComponent>(entity).tagName();
  if (!target.namespacePrefix.empty() ||
      std::string_view(target.name).find(':') != std::string_view::npos) {
    return WriteError{WriteErrorType::InvalidProcessingInstruction,
                      RcString("Processing instruction target must not contain ':'")};
  }
  if (std::optional<WriteError> err = ValidateQualifiedName(target, "processing instruction")) {
    return err;
  }
  if (IsReservedXmlPiTarget(target.name)) {
    return WriteError{WriteErrorType::InvalidProcessingInstruction,
                      RcString("Processing instruction target 'xml' is reserved")};
  }
  if (!HasOnlyValidXmlCharacters(val)) {
    return WriteError{WriteErrorType::InvalidCharacter,
                      RcString("Processing instruction contains forbidden XML characters")};
  }
  if (val.find("?>") != std::string_view::npos) {  // NOLINT(banned_patterns: xml-scan xml-writer)
    return WriteError{WriteErrorType::InvalidProcessingInstruction,
                      RcString("Processing instruction contains '?>'")};
  }
  out.append("<?");
  AppendQualifiedName(out, target);
  if (!val.empty()) {
    out.push_back(' ');
    out.append(val);
  }
  out.append("?>");
  return std::nullopt;
}

std::optional<WriteError> WriteNonElementNode(const Registry& registry, Entity entity,
                                              XMLNodeType type, std::string& out) {
  const std::string_view val = EntityValue(registry, entity);
  switch (type) {
    case XMLNodeType::Data: return AppendTextData(val, out);
    case XMLNodeType::CData: return WriteCData(val, out);
    case XMLNodeType::Comment: return WriteComment(val, out);
    case XMLNodeType::DocType:
      if (!HasOnlyValidXmlCharacters(val)) {
        return WriteError{WriteErrorType::InvalidCharacter,
                          RcString("DOCTYPE contains characters forbidden in XML")};
      }
      out.append("<!DOCTYPE ");
      out.append(val);
      out.push_back('>');
      return std::nullopt;
    case XMLNodeType::ProcessingInstruction:
      return WriteProcessingInstruction(registry, entity, val, out);
    case XMLNodeType::XMLDeclaration:
      out.append("<?xml");
      if (std::optional<WriteError> err = AppendAttributes(registry, entity, out)) {
        return err;
      }
      out.append("?>");
      return std::nullopt;
    case XMLNodeType::Document:
    case XMLNodeType::Element: break;
  }
  return std::nullopt;
}

constexpr std::size_t kMaxXmlWriteDepth = 512;

bool IsWritableChild(const Registry& registry, Entity child,
                     const internal::XmlEntityWriteOptions& options) {
  const bool isXmlNode = registry.all_of<components::XMLNodeTypeComponent>(child);
  const bool isExtraElement =
      options.isElementEntity != nullptr && options.isElementEntity(registry, child);
  if (!isXmlNode && !isExtraElement) {
    return false;
  }
  return options.skipEntity == nullptr || !options.skipEntity(registry, child);
}

bool HasWritableChild(const Registry& registry, const TreeComponent& tree,
                      const internal::XmlEntityWriteOptions& options) {
  for (Entity child = tree.firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (IsWritableChild(registry, child, options)) {
      return true;
    }
  }
  return false;
}

/// Add the prefix of every element and attribute name in the subtree of \p entity to \p prefixes.
/// An element without a prefix adds the empty one, which stands for the default namespace.
void CollectNamespacePrefixes(const Registry& registry, Entity entity,
                              const internal::XmlEntityWriteOptions& options, std::size_t depth,
                              std::set<RcString>& prefixes) {
  if (depth > kMaxXmlWriteDepth || EntityNodeType(registry, entity) != XMLNodeType::Element) {
    return;
  }
  const TreeComponent& tree = registry.get<TreeComponent>(entity);
  const XMLQualifiedNameRef tag = tree.tagName();
  prefixes.insert(RcString(SplitName(tag).prefix.value_or("")));
  if (const auto* attrs = registry.try_get<AttributesComponent>(entity)) {
    attrs->forEachAttributeName([&prefixes](const XMLQualifiedNameRef& name) {
      if (const std::optional<std::string_view> prefix = SplitName(name).prefix) {
        prefixes.insert(RcString(*prefix));
      }
    });
  }
  for (Entity child = tree.firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (IsWritableChild(registry, child, options)) {
      CollectNamespacePrefixes(registry, child, options, depth + 1, prefixes);
    }
  }
}

/// Whether \p prefix is bound by the XML Namespaces specification and never declared.
bool IsReservedPrefix(std::string_view prefix) {
  return prefix == "xml" || prefix == "xmlns";
}

/// Whether \p entity itself has a namespace declaration for \p prefix.
bool DeclaresPrefix(const Registry& registry, Entity entity, const RcString& prefix) {
  const auto* attrs = registry.try_get<AttributesComponent>(entity);
  if (attrs == nullptr) {
    return false;
  }
  if (prefix.empty()) {
    return attrs->hasAttribute("xmlns");
  }
  SmallString<64> lexicalName("xmlns:");
  lexicalName.append(prefix);
  return attrs->hasAttribute(XMLQualifiedNameRef("xmlns", prefix)) ||
         attrs->hasAttribute(XMLQualifiedNameRef(lexicalName.view()));
}

/// Look up \p prefix from \p root upwards, then from the scope in \p options.
std::optional<RcString> InheritedNamespaceUri(const Registry& registry, Entity root,
                                              const internal::XmlEntityWriteOptions& options,
                                              const RcString& prefix) {
  const auto* namespaces = registry.ctx().find<components::XMLNamespaceContext>();
  if (namespaces == nullptr) {
    return std::nullopt;
  }
  if (std::optional<RcString> uri = namespaces->getNamespaceUri(registry, root, prefix)) {
    return uri;
  }
  return namespaces->getNamespaceUri(registry, options.inheritedNamespaceScope, prefix);
}

/// Append the declaration of \p prefix, or of the default namespace if it is empty.
std::optional<WriteError> AppendNamespaceDeclaration(const RcString& prefix, std::string_view uri,
                                                     std::string& out) {
  const std::optional<RcString> escaped = EscapeAttributeValue(uri, '"');
  if (!escaped.has_value()) {
    return WriteError{WriteErrorType::InvalidCharacter,
                      RcString("Namespace URI contains characters forbidden in XML")};
  }
  out.append(prefix.empty() ? " xmlns" : " xmlns:");
  out.append(prefix);
  out.append("=\"");
  out.append(*escaped);
  out.push_back('"');
  return std::nullopt;
}

/// Whether \p root belongs to the root namespace of \p options.
bool IsRootInNamespace(const Registry& registry, Entity root,
                       const internal::XmlEntityWriteOptions& options) {
  return !options.rootNamespaceUri.empty() &&
         (options.isInRootNamespace == nullptr ||
          options.isInRootNamespace(registry, root).value_or(true));
}

/// Default namespace that the text of \p entity needs, where \p inherited is in scope.
RcString DefaultNamespaceUri(const Registry& registry, Entity entity,
                             const internal::XmlEntityWriteOptions& options,
                             const RcString& inherited) {
  const auto* attrs = registry.try_get<AttributesComponent>(entity);
  if (attrs != nullptr && attrs->hasAttribute("xmlns")) {
    return attrs->getAttribute("xmlns").value();
  }
  const XMLQualifiedNameRef tag = registry.get<TreeComponent>(entity).tagName();
  if (options.isInRootNamespace == nullptr || SplitName(tag).prefix.has_value()) {
    return inherited;
  }
  const bool inherits = inherited == options.rootNamespaceUri;
  const bool belongs = options.isInRootNamespace(registry, entity).value_or(inherits);
  if (belongs == inherits) {
    return inherited;
  }
  return belongs ? RcString(options.rootNamespaceUri) : RcString();
}

/// Prefixes and URIs of the namespace declarations that \p options ask for at \p root.
std::map<RcString, RcString> WantedNamespaces(const Registry& registry, Entity root,
                                              const internal::XmlEntityWriteOptions& options) {
  std::map<RcString, RcString> declarations;
  if (options.inheritedNamespaceScope != entt::null) {
    std::set<RcString> prefixes;
    CollectNamespacePrefixes(registry, root, options, 0, prefixes);
    for (const RcString& prefix : prefixes) {
      declarations.emplace(
          prefix, InheritedNamespaceUri(registry, root, options, prefix).value_or(RcString()));
    }
  }
  if (IsRootInNamespace(registry, root, options)) {
    const XMLQualifiedNameRef tag = registry.get<TreeComponent>(root).tagName();
    declarations.insert_or_assign(RcString(SplitName(tag).prefix.value_or("")),
                                  RcString(options.rootNamespaceUri));
  }
  return declarations;
}

/// Append the namespace declarations that \p options ask for and that \p root does not have.
/// \p defaultUri receives the default namespace for the children of \p root.
std::optional<WriteError> AppendMissingNamespaces(const Registry& registry, Entity root,
                                                  const internal::XmlEntityWriteOptions& options,
                                                  RcString& defaultUri, std::string& out) {
  std::map<RcString, RcString> declarations = WantedNamespaces(registry, root, options);
  const auto defaultDeclaration = declarations.find(RcString());
  const bool needsDefault = defaultDeclaration != declarations.end();
  defaultUri = DefaultNamespaceUri(registry, root, options,
                                   needsDefault ? defaultDeclaration->second : RcString());
  if (needsDefault) {
    defaultDeclaration->second = defaultUri;
  }

  for (const auto& [prefix, uri] : declarations) {
    // Only the default namespace can be declared as empty.
    const bool canDeclare = !uri.empty() || prefix.empty();
    if (!canDeclare || IsReservedPrefix(prefix) || DeclaresPrefix(registry, root, prefix)) {
      continue;
    }
    if (std::optional<WriteError> err = AppendNamespaceDeclaration(prefix, uri, out)) {
      return err;
    }
  }
  return std::nullopt;
}

std::optional<WriteError> WriteEntityRecursive(const Registry& registry, Entity entity,
                                               const internal::XmlEntityWriteOptions& options,
                                               const RcString* parentDefaultUri, std::size_t depth,
                                               std::string& out);

std::optional<WriteError> WriteChildren(const Registry& registry, const TreeComponent& tree,
                                        const internal::XmlEntityWriteOptions& options,
                                        const RcString& defaultUri, std::size_t depth,
                                        std::string& out) {
  for (Entity child = tree.firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (!IsWritableChild(registry, child, options)) {
      continue;
    }
    if (std::optional<WriteError> err =
            WriteEntityRecursive(registry, child, options, &defaultUri, depth + 1, out)) {
      return err;
    }
  }
  return std::nullopt;
}

std::optional<WriteError> WriteElementEntity(const Registry& registry, Entity entity,
                                             const internal::XmlEntityWriteOptions& options,
                                             const RcString* parentDefaultUri, std::size_t depth,
                                             std::string& out) {
  const TreeComponent& tree = registry.get<TreeComponent>(entity);
  const XMLQualifiedName& tag = tree.tagName();
  if (std::optional<WriteError> err = ValidateQualifiedName(tag, "element")) {
    return err;
  }
  out.push_back('<');
  AppendQualifiedName(out, tag);
  RcString defaultUri;
  if (parentDefaultUri == nullptr) {
    if (std::optional<WriteError> err =
            AppendMissingNamespaces(registry, entity, options, defaultUri, out)) {
      return err;
    }
  } else {
    defaultUri = DefaultNamespaceUri(registry, entity, options, *parentDefaultUri);
    if (defaultUri != *parentDefaultUri && !DeclaresPrefix(registry, entity, RcString())) {
      // The URI is empty or the one in the options, so it can always be written.
      std::ignore = AppendNamespaceDeclaration(RcString(), defaultUri, out);
    }
  }
  if (std::optional<WriteError> err = AppendAttributes(registry, entity, out)) {
    return err;
  }

  if (!HasWritableChild(registry, tree, options)) {
    out.append("/>");
    return std::nullopt;
  }
  out.push_back('>');
  if (std::optional<WriteError> err =
          WriteChildren(registry, tree, options, defaultUri, depth, out)) {
    return err;
  }
  out.append("</");
  AppendQualifiedName(out, tag);
  out.push_back('>');
  return std::nullopt;
}

std::optional<WriteError> WriteEntityRecursive(const Registry& registry, Entity entity,
                                               const internal::XmlEntityWriteOptions& options,
                                               const RcString* parentDefaultUri, std::size_t depth,
                                               std::string& out) {
  if (depth > kMaxXmlWriteDepth) {
    return WriteError{WriteErrorType::NestingLimitExceeded,
                      RcString("XML nesting depth exceeds writer limit")};
  }
  const XMLNodeType type = EntityNodeType(registry, entity);
  if (type == XMLNodeType::Document) {
    return WriteChildren(registry, registry.get<TreeComponent>(entity), options, RcString(), depth,
                         out);
  }
  if (type == XMLNodeType::Element) {
    return WriteElementEntity(registry, entity, options, parentDefaultUri, depth, out);
  }
  return WriteNonElementNode(registry, entity, type, out);
}

}  // namespace

namespace internal {

bool IsValidXmlNCName(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  std::size_t pos = 0;
  std::uint32_t cp = 0;
  if (!DecodeUtf8Scalar(name, pos, cp) || !IsNameStartChar(cp)) {
    return false;
  }
  while (pos < name.size()) {
    if (!DecodeUtf8Scalar(name, pos, cp) || !IsNameChar(cp)) {
      return false;
    }
  }
  return true;
}

Expected<std::string, WriteError> WriteXmlEntity(EntityHandle root, XmlEntityWriteOptions options) {
  if (!root.registry() || !root.valid()) {
    return Unexpected(
        WriteError{WriteErrorType::InvalidName, RcString("Cannot serialize an invalid entity")});
  }
  std::string out;
  const RcString* parentDefaultUri =
      options.parentDefaultNamespaceUri.has_value() ? &*options.parentDefaultNamespaceUri : nullptr;
  if (std::optional<WriteError> err = WriteEntityRecursive(*root.registry(), root.entity(), options,
                                                           parentDefaultUri, 0, out)) {
    return Unexpected(std::move(*err));
  }
  return out;
}

}  // namespace internal

}  // namespace donner::xml
