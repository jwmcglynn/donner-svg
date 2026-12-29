#include "donner/svg/source/tests/SourceViewTestUtils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <iterator>
#include <sstream>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/tests/DocumentParityCheck.h"

namespace donner::svg::source {
namespace {

std::string DescribeRange(const std::optional<SourceRange>& range) {
  if (!range || !range->start.offset || !range->end.offset) {
    return "none";
  }
  return std::to_string(*range->start.offset) + "-" + std::to_string(*range->end.offset);
}

std::string DescribeNode(const xml::XMLNode& node) {
  std::ostringstream line;
  line << "node type " << static_cast<int>(node.type()) << " " << node.tagName() << " "
       << DescribeRange(node.getNodeLocation());
  if (node.type() == xml::XMLNode::Type::Element) {
    line << " opening " << DescribeRange(node.getOpeningTagLocation()) << " closing "
         << DescribeRange(node.getClosingTagLocation());
  }
  for (const xml::XMLQualifiedNameRef& name : node.attributes()) {
    const auto location = node.getAttributeSourceLocation(name);
    line << " " << name << " ";
    if (location) {
      line << DescribeRange(location->fullRange) << " value "
           << DescribeRange(location->valueRange);
    } else {
      line << "none";
    }
  }
  return std::move(line).str();
}

/// Whether \p lhs and \p rhs are texts without anything between them in the source.
bool AreTouchingTexts(const xml::XMLNode& lhs, const xml::XMLNode& rhs) {
  if (lhs.type() != xml::XMLNode::Type::Data || rhs.type() != xml::XMLNode::Type::Data) {
    return false;
  }
  const std::optional<SourceRange> first = lhs.getNodeLocation();
  const std::optional<SourceRange> second = rhs.getNodeLocation();
  return first && second && first->end.offset && first->end.offset == second->start.offset;
}

/// Whether \p node is a text without any characters. A view makes one for a reference to an empty
/// entity that touches no other text.
bool IsEmptyText(const xml::XMLNode& node) {
  return node.type() == xml::XMLNode::Type::Data && node.value().value_or(RcString()).empty();
}

/// The children of \p node. Without \p emptyTexts, texts without characters are left out.
std::vector<xml::XMLNode> ChildrenOf(const xml::XMLNode& node, bool emptyTexts) {
  std::vector<xml::XMLNode> children;
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    if (emptyTexts || !IsEmptyText(*child)) {
      children.push_back(*child);
    }
  }
  return children;
}

/// Add a line for each node below \p node to \p lines. With \p asParsed, empty texts are left out
/// and texts that touch in the source get one line, because a parser makes one node of them.
void AppendRanges(const xml::XMLNode& node, const std::string& indent, bool asParsed,
                  std::vector<std::string>& lines) {
  const std::vector<xml::XMLNode> children = ChildrenOf(node, /*emptyTexts=*/!asParsed);
  for (std::size_t i = 0; i < children.size(); ++i) {
    const std::size_t first = i;
    while (asParsed && i + 1 < children.size() && AreTouchingTexts(children[i], children[i + 1])) {
      ++i;
    }
    if (first == i) {
      lines.push_back(indent + DescribeNode(children[i]));
      AppendRanges(children[i], indent + "  ", asParsed, lines);
    } else {
      const SourceRange range{children[first].getNodeLocation()->start,
                              children[i].getNodeLocation()->end};
      lines.push_back(indent + "node type 2  " + DescribeRange(range));
    }
  }
}

/// Whether there is an empty text below \p node.
bool HasEmptyText(const xml::XMLNode& node) {
  return std::ranges::any_of(ChildrenOf(node, /*emptyTexts=*/true), [](const xml::XMLNode& child) {
    return IsEmptyText(child) || HasEmptyText(child);
  });
}

/// Add the empty texts below \p node at the same places below \p parsed. Stops where the children
/// differ, which the comparison reports.
void CopyEmptyTexts(const xml::XMLNode& node, xml::XMLNode parsed, xml::XMLDocument& document) {
  std::optional<xml::XMLNode> place = parsed.firstChild();
  for (const xml::XMLNode& child : ChildrenOf(node, /*emptyTexts=*/true)) {
    const bool parsedIsEmpty = place && IsEmptyText(*place);
    if (IsEmptyText(child)) {
      if (parsedIsEmpty) {
        place = place->nextSibling();
      } else {
        parsed.insertBefore(xml::XMLNode::CreateDataNode(document, ""), place);
      }
      continue;
    }
    if (parsedIsEmpty) {
      place = place->nextSibling();
    }
    if (!place) {
      return;
    }
    CopyEmptyTexts(child, *place, document);
    place = place->nextSibling();
  }
}

/// Compare \p view with a new view of the same text that has the same empty texts, so that they are
/// no difference and everything next to them is still compared.
tests::ParityReport CompareWithEmptyTexts(SourceView& view, std::uint64_t beforeRevision,
                                          const SourceView::Options& options,
                                          const tests::DocumentParityOptions& parityOptions) {
  SVGDocument::Settings settings;
  settings.documentUrl =
      view.document().registry().ctx().get<components::SVGDocumentContext>().documentUrl;
  SourceView parsed = OpenView(view.sourceText(), options, std::move(settings));
  xml::XMLDocument document = parsed.document().xmlDocument();
  CopyEmptyTexts(view.document().xmlDocument().root(), document.root(), document);
  return tests::CompareDocumentsParity(view.document(), parsed.document(), beforeRevision,
                                       parityOptions);
}

/// Add a line with the place, name and value of each node below \p node to \p lines.
void AppendNodes(const xml::XMLNode& node, const std::string& indent,
                 std::vector<std::string>& lines) {
  for (const xml::XMLNode& child : ChildrenOf(node, /*emptyTexts=*/true)) {
    std::string line = indent + DescribeNode(child);
    if (child.type() != xml::XMLNode::Type::Element) {
      line += " \"" + std::string(child.value().value_or(RcString())) + "\"";
    }
    lines.push_back(std::move(line));
    AppendNodes(child, indent + "  ", lines);
  }
}

/// Add the lines of \p actual and \p expected that are not equal to \p differences.
void AppendDifferentLines(const std::vector<std::string>& actual,
                          const std::vector<std::string>& expected,
                          std::vector<std::string>& differences) {
  for (std::size_t i = 0; i < std::max(actual.size(), expected.size()); ++i) {
    const std::string actualLine = i < actual.size() ? actual[i] : "nothing";
    const std::string expectedLine = i < expected.size() ? expected[i] : "nothing";
    if (actualLine != expectedLine) {
      differences.push_back("position: " + actualLine + ", new view: " + expectedLine);
    }
  }
}

}  // namespace

std::string InSvg(std::string_view content) {
  return R"(<svg xmlns="http://www.w3.org/2000/svg">)" + std::string(content) + "</svg>";
}

SourceView OpenView(std::string_view text, const SourceView::Options& options,
                    SVGDocument::Settings settings) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SourceView> opened = SourceView::Open(text, warnings, options, std::move(settings));
  EXPECT_FALSE(opened.hasError()) << opened.error() << "\n" << text;
  return std::move(opened).result();
}

std::optional<ParseDiagnostic> OpenError(std::string_view text, const SourceView::Options& options,
                                         SVGDocument::Settings settings) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SourceView> opened = SourceView::Open(text, warnings, options, std::move(settings));
  return opened.hasError() ? std::make_optional(opened.error()) : std::nullopt;
}

std::string ApplyToText(std::string text, const TextEdit& edit) {
  const std::size_t start = text.find(edit.needle);
  if (start == std::string::npos) {
    ADD_FAILURE() << "\"" << edit.needle << "\" is not in " << text;
    return text;
  }
  return text.replace(start, edit.needle.size(), edit.replacement);
}

SourceEditResult ApplyToPane(SourceView& view, const TextEdit& edit, bool whileTyping) {
  const std::size_t start = view.paneText().find(edit.needle);
  if (start == std::string::npos) {
    ADD_FAILURE() << "\"" << edit.needle << "\" is not in " << view.paneText();
    return SourceEditResult{.refused = true};
  }
  return view.applyEdit(SourceEdit{
      .start = start,
      .end = start + edit.needle.size(),
      .replacement = edit.replacement,
      .expectedVersion = view.sourceVersion(),
      .deferDraftRetry = whileTyping,
  });
}

void PrintTo(const SourceEditResult& result, std::ostream* os) {
  *os << "accepted " << result.accepted << ", draft " << result.keptAsDraft << ", limit "
      << result.limitExceeded << ", refused " << result.refused;
  if (result.diagnostic) {
    *os << ", \"" << result.diagnostic->reason << "\"";
  }
}

std::vector<std::string> DescribeRanges(const SourceView& view) {
  std::vector<std::string> lines;
  AppendRanges(view.document().xmlDocument().root(), "", /*asParsed=*/false, lines);
  return lines;
}

std::vector<std::string> DifferencesFromFreshParse(SourceView& view, std::uint64_t beforeRevision,
                                                   const SourceView::Options& options) {
  std::vector<std::string> differences;
  if (view.hasDrafts()) {
    differences.push_back("open draft: " + view.paneText());
  }
  if (!view.verifyLengthSumsForTesting()) {
    differences.emplace_back("the lengths do not add up");
  }

  tests::DocumentParityOptions parityOptions;
  parityOptions.parseOptions = options.parseOptions;
  const std::optional<ParseDiagnostic> error = OpenError(view.sourceText(), options);
  const tests::ParityReport report =
      !error && HasEmptyText(view.document().xmlDocument().root())
          ? CompareWithEmptyTexts(view, beforeRevision, options, parityOptions)
          : tests::CompareEditedDocumentToFreshParse(view.document(), beforeRevision,
                                                     view.sourceText(), parityOptions);
  for (const tests::ParityMismatch& mismatch : report.mismatches) {
    std::ostringstream line;
    line << mismatch;
    differences.push_back(std::move(line).str());
  }

  if (error) {
    differences.push_back("the text does not open: " + error->reason.str());
    return differences;
  }
  std::vector<std::string> actual;
  AppendRanges(view.document().xmlDocument().root(), "", /*asParsed=*/true, actual);
  const SourceView parsed = OpenView(view.sourceText(), options);
  std::vector<std::string> expected;
  AppendRanges(parsed.document().xmlDocument().root(), "", /*asParsed=*/true, expected);
  AppendDifferentLines(actual, expected, differences);
  return differences;
}

std::vector<std::string> DifferencesInContent(SourceView& view) {
  std::vector<std::string> differences = DifferencesFromFreshParse(view, 0);
  std::erase_if(differences,
                [](const std::string& line) { return line.starts_with("[Revision]"); });
  return differences;
}

std::ostream& operator<<(std::ostream& os, const ViewState& state) {
  os << "revision " << state.revision << "\nsource: " << state.sourceText
     << "\npane: " << state.paneText;
  for (const std::string& line : state.ranges) {
    os << "\n" << line;
  }
  return os;
}

std::vector<std::string> DifferencesInNodes(const SourceView& view,
                                            const SourceView::Options& options) {
  std::vector<std::string> actual;
  AppendNodes(view.document().xmlDocument().root(), "", actual);
  const SourceView parsed = OpenView(view.sourceText(), options);
  std::vector<std::string> expected;
  AppendNodes(parsed.document().xmlDocument().root(), "", expected);
  std::vector<std::string> differences;
  AppendDifferentLines(actual, expected, differences);
  return differences;
}

std::vector<std::string> DifferencesAfterSourceEdits(SourceView& view, std::uint64_t beforeRevision,
                                                     const SourceView::Options& options) {
  std::vector<std::string> differences = DifferencesFromFreshParse(view, beforeRevision, options);
  std::ranges::move(DifferencesInNodes(view, options), std::back_inserter(differences));
  return differences;
}

ViewState StateOf(const SourceView& view) {
  return ViewState{
      .sourceText = std::string(view.sourceText()),
      .paneText = view.paneText(),
      .revision = view.document().handle()->revision(),
      .ranges = DescribeRanges(view),
  };
}

std::shared_ptr<const AttributeChangeCounts> CountAttributeChanges(SVGDocument& document) {
  auto counts = std::make_shared<AttributeChangeCounts>();
  auto& context = document.registry().ctx().get<donner::components::TreeMutationContext>();
  context.modelHooks.applyAttribute = [counts, original = context.modelHooks.applyAttribute](
                                          EntityHandle element,
                                          const xml::XMLQualifiedNameRef& name, bool removed,
                                          bool markSettledTransformPaint) {
    ++(*counts)[{element.entity(), std::string(std::string_view(name.name))}];
    original(element, name, removed, markSettledTransformPaint);
  };
  return counts;
}

std::size_t BytesOfParsedValues(SVGDocument& document) {
  return document.registry()
      .ctx()
      .get<components::ParsedPayloadResourceBudget>()
      .securityStats()
      .retainedBytes;
}

}  // namespace donner::svg::source
