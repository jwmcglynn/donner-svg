/// @file
/// Fuzzer that compares the document type declaration that a SourceView finds in a text with the
/// one that the XML parser reads, and the entities that both declare.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/RcString.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/components/EntityDeclarationsContext.h"
#include "donner/svg/source/SourceViewInternal.h"

namespace donner::svg::source {
namespace {

using xml::components::EntityDeclarationsContext;
using xml::components::EntityType;

constexpr std::size_t kMaxInputBytes = 4096;
constexpr std::size_t kMaxEntityNames = 64;

void Require(bool condition, std::string_view reason) {
  if (!condition) {
    std::cerr << "Document type check failed: " << reason << '\n';
    std::abort();
  }
}

/// Parse like a SourceView does, with small limits.
std::optional<xml::XMLDocument> Parse(std::string_view text) {
  xml::XMLParser::Options options = xml::XMLParser::Options::ParseAll();
  options.maximumInputSize = 2 * kMaxInputBytes;
  options.maxElements = 256;
  options.maxNestingDepth = 32;
  options.maxEntitySubstitutions = 16;
  ParseResult<xml::XMLDocument> result = xml::XMLParser::Parse(text, options);
  if (result.hasError()) {
    return std::nullopt;
  }
  return std::move(result.result());
}

/// The first document type declaration below \p root in document order.
std::optional<xml::XMLNode> FindDoctypeNode(const xml::XMLNode& root) {
  std::vector<xml::XMLNode> pending{root};
  while (!pending.empty()) {
    const xml::XMLNode node = pending.back();
    pending.pop_back();
    if (node.type() == xml::XMLNode::Type::DocType) {
      return node;
    }
    for (std::optional<xml::XMLNode> child = node.lastChild(); child;
         child = child->previousSibling()) {
      pending.push_back(*child);
    }
  }
  return std::nullopt;
}

/// The bytes of \p node in \p text.
std::string_view TextOfNode(const xml::XMLNode& node, std::string_view text) {
  const std::optional<SourceRange> range = node.getNodeLocation();
  Require(range && range->start.offset && range->end.offset &&
              *range->start.offset <= *range->end.offset && *range->end.offset <= text.size(),
          "the parsed declaration has no valid range");
  return text.substr(*range->start.offset, *range->end.offset - *range->start.offset);
}

/// Every name in \p text that follows `<!ENTITY`, whether it is declared there or not.
std::vector<std::string_view> FindEntityNames(std::string_view text) {
  constexpr std::string_view kDeclaration = "<!ENTITY";
  std::vector<std::string_view> names;
  for (std::size_t position = text.find(kDeclaration);
       position != std::string_view::npos && names.size() < kMaxEntityNames;
       position = text.find(kDeclaration, position)) {
    position += kDeclaration.size();
    const std::size_t start = std::min(text.find_first_not_of(" \t\r\n%", position), text.size());
    const std::size_t end = std::min(text.find_first_of(" \t\r\n\"'<>", start), text.size());
    names.push_back(text.substr(start, end - start));
  }
  return names;
}

std::optional<std::pair<RcString, bool>> FindEntity(xml::XMLDocument& document, EntityType type,
                                                    std::string_view name) {
  const auto* context = document.registry().ctx().find<EntityDeclarationsContext>();
  return context == nullptr ? std::nullopt : context->getEntityDeclaration(type, name);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (size > kMaxInputBytes) {
    return 0;
  }
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  const auto transcoded = xml::XMLParser::TranscodeToUtf8(input, 2 * kMaxInputBytes);
  if (transcoded.hasError()) {
    return 0;
  }
  const std::string text = transcoded.result().value_or(std::string(input));
  std::optional<xml::XMLDocument> document = Parse(text);
  if (!document) {
    return 0;
  }

  const std::optional<xml::XMLNode> node = FindDoctypeNode(document->root());
  const std::string declaration = ExtractDoctypeDeclaration(text);
  Require(ContainsDoctype(text) == node.has_value(), "only one side finds a declaration");
  Require(declaration == (node ? TextOfNode(*node, text) : std::string_view()),
          "the text of the declaration differs");

  std::optional<xml::XMLDocument> declared = Parse(declaration + "<svg/>");
  if (!declared) {
    Require(false, "the declaration cannot be parsed by itself");
    return 0;
  }
  for (const std::string_view name : FindEntityNames(text)) {
    for (const EntityType type : {EntityType::General, EntityType::Parameter}) {
      Require(FindEntity(*document, type, name) == FindEntity(*declared, type, name),
              "the declaration has other entities than the document");
    }
  }
  return 0;
}

}  // namespace donner::svg::source
