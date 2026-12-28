#pragma once
/// @file
/// Helpers for tests that edit a document through its \ref donner::svg::source::SourceView.

#include <gmock/gmock.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"

namespace donner::svg::source {

/// Put \p content into an `<svg>` root element.
std::string InSvg(std::string_view content);

/// Open \p text with a source view. Adds a test failure if it does not parse.
SourceView OpenView(std::string_view text, const SourceView::Options& options = {},
                    SVGDocument::Settings settings = {});

/// The error of opening \p text with a source view, or `std::nullopt` if it opens.
std::optional<ParseDiagnostic> OpenError(std::string_view text,
                                         const SourceView::Options& options = {},
                                         SVGDocument::Settings settings = {});

/// Replaces the first occurrence of \ref needle in the text of the source pane.
struct TextEdit {
  std::string needle;       ///< Text to find.
  std::string replacement;  ///< Text that takes its place.
};

/// \p text after \p edit. Adds a test failure if the needle is not in it.
std::string ApplyToText(std::string text, const TextEdit& edit);

/// Apply \p edit to the source pane of \p view.
///
/// @param whileTyping Whether other drafts and a read of the whole text wait for a pause.
SourceEditResult ApplyToPane(SourceView& view, const TextEdit& edit, bool whileTyping = false);

/// Print \p result for test failures. Found by GoogleTest.
void PrintTo(const SourceEditResult& result, std::ostream* os);

/// Lines with the positions of every node and attribute of the document of \p view.
std::vector<std::string> DescribeRanges(const SourceView& view);

/**
 * Lines with everything that differs between \p view and a new view of its text: open drafts,
 * lengths, tree, text, typed values, styles, positions, and a revision that did not grow. Texts
 * that touch in the source count as one node for the positions, and empty texts are ignored.
 *
 * @param view View to check.
 * @param beforeRevision Revision of the document before the edit.
 * @param options Options that \p view was opened with.
 */
std::vector<std::string> DifferencesFromFreshParse(SourceView& view, std::uint64_t beforeRevision,
                                                   const SourceView::Options& options = {});

/// Like \ref DifferencesFromFreshParse, for changes of the text that may keep the revision, such as
/// a space in a tag.
std::vector<std::string> DifferencesInContent(SourceView& view);

/**
 * Lines with every node of the document of \p view that a new view of the accepted text has
 * otherwise: its place, name and value. Texts that touch are not merged and empty texts count.
 *
 * An edit in the source pane leaves the nodes that a new view has. A change on the canvas may not:
 * a removed element leaves the texts around it apart, an inserted text stays next to its neighbor,
 * and `setValue` can empty a text. Do not use this after such a change. Changed attributes are
 * fine.
 *
 * @param view View to check. It may have drafts.
 * @param options Options that \p view was opened with.
 */
std::vector<std::string> DifferencesInNodes(const SourceView& view,
                                            const SourceView::Options& options = {});

/// \ref DifferencesFromFreshParse and \ref DifferencesInNodes, for views that were only edited in
/// the source pane.
std::vector<std::string> DifferencesAfterSourceEdits(SourceView& view, std::uint64_t beforeRevision,
                                                     const SourceView::Options& options = {});

/// Everything that a refused edit must leave as it was.
struct ViewState {
  std::string sourceText;           ///< Accepted text.
  std::string paneText;             ///< Text of the source pane.
  std::uint64_t revision = 0;       ///< Revision of the document.
  std::vector<std::string> ranges;  ///< Result of \ref DescribeRanges.

  /// Compare all members.
  bool operator==(const ViewState&) const = default;
};

/// Print \p state for test failures.
std::ostream& operator<<(std::ostream& os, const ViewState& state);

/// The current state of \p view.
ViewState StateOf(const SourceView& view);

/// Number of changes of each attribute of each element that a document was told about.
using AttributeChangeCounts = std::map<std::pair<Entity, std::string>, int>;

/// Count the changes of attributes in \p document from now on.
std::shared_ptr<const AttributeChangeCounts> CountAttributeChanges(SVGDocument& document);

/// Bytes that the budget of \p document is charged for parsed values.
std::size_t BytesOfParsedValues(SVGDocument& document);

/// Matches a \ref SourceEditResult of an edit that the document accepted.
MATCHER(IsAccepted, negation ? "is not accepted" : "is accepted") {
  if (arg.diagnostic) {
    *result_listener << "with the diagnostic \"" << arg.diagnostic->reason << "\"";
  }
  return arg.accepted && !arg.keptAsDraft && !arg.refused;
}

/// Matches a \ref SourceEditResult of an edit that stays a draft because of its syntax.
MATCHER(IsSyntaxDraft, negation ? "is not a syntax draft" : "is a syntax draft") {
  if (arg.diagnostic) {
    *result_listener << "with the diagnostic \"" << arg.diagnostic->reason << "\"";
  }
  return !arg.accepted && arg.keptAsDraft && !arg.limitExceeded;
}

/// Matches a \ref SourceEditResult of an edit that stays a draft because of a resource limit.
MATCHER(IsLimitDraft, negation ? "is not a limit draft" : "is a limit draft") {
  if (arg.diagnostic) {
    *result_listener << "with the diagnostic \"" << arg.diagnostic->reason << "\"";
  }
  return !arg.accepted && arg.keptAsDraft && arg.limitExceeded;
}

/// Matches the same element as \p expected, not one that only looks like it.
MATCHER_P(IsElement, expected, negation ? "is another element" : "is the same element") {
  *result_listener << "which is an element in "
                   << (arg.entityHandle().registry() == expected.entityHandle().registry()
                           ? "the same document"
                           : "another document");
  return arg == expected;
}

}  // namespace donner::svg::source
