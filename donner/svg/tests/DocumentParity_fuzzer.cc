/// @file
/// Fuzzer running random sequences of structured DOM and incremental source edits on SVG documents
/// through SourceView and checking parity against a fresh parse of the resulting source text.

#include <fuzzer/FuzzedDataProvider.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/PackagedResourceTestProvider.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/DocumentParityCheck.h"

namespace donner::svg::tests {
namespace {

constexpr bool kEnableStructuredAttrEdits = true;
constexpr bool kEnableStructuredTreeEdits = true;
constexpr bool kEnableStructuredTextEdits = true;
constexpr bool kEnableArbitrarySourceEdits = true;
constexpr bool kEnableParityAfterArbitrarySourceEdits = true;
constexpr bool kEnableElementMovesWithTrivia = true;
constexpr bool kEnableTypedSetters = true;
constexpr bool kEnableRawXmlNodeEdits = true;

constexpr std::size_t kMaxSteps = 12;
constexpr std::size_t kMaxSourceBytes = 4096;

constexpr std::array<std::string_view, 4> kSeedDocuments = {
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><g id="g"><rect id="r" x="1" y="2" width="6" height="6" fill="red"/><circle id="c" cx="10" cy="10" r="3" fill="blue"/></g></svg>)",
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><style>rect{fill:red}</style><rect id="r" width="8" height="8"/><text id="t" x="1" y="8">hi</text></svg>)",
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><defs><linearGradient id="lg"><stop offset="0" stop-color="red"/></linearGradient></defs><rect id="r" width="8" height="8" fill="url(#lg)"/></svg>)svg",
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><g id="a"/><g id="b"><rect id="r" width="4" height="4"/></g></svg>)",
};

constexpr std::array<std::string_view, 8> kAttrNames = {
    "fill", "stroke", "opacity", "width", "height", "class", "id", "transform",
};

constexpr std::array<std::string_view, 8> kAttrValues = {
    "red", "blue", "0.5", "10", "5", "cls", "x1", "translate(1 2)",
};

constexpr std::array<std::string_view, 4> kPlainTextValues = {
    "",
    " ",
    "abc",
    "hello",
};

constexpr std::array<std::string_view, 8> kSourceSnippets = {
    "",
    " ",
    R"( fill="green")",
    R"( opacity="0.4")",
    R"(<rect width="3" height="3"/>)",
    R"(<circle cx="4" cy="4" r="2"/>)",
    "abc",
    "<!--c-->",
};

std::vector<SVGElement> CollectElements(SVGDocument& doc) {
  std::vector<SVGElement> elements;
  std::vector<SVGElement> stack;
  stack.push_back(doc.svgElement());
  while (!stack.empty() && elements.size() < 64) {
    SVGElement current = stack.back();
    stack.pop_back();
    elements.push_back(current);
    for (std::optional<SVGElement> child = current.firstChild(); child;
         child = child->nextSibling()) {
      stack.push_back(*child);
    }
  }
  return elements;
}

struct StepOutcome {
  bool appliedWithoutDiagnostic = false;
  bool expectRevisionBump = false;
};

StepOutcome FuzzSetAttr(FuzzedDataProvider& fdp, source::SourceView& view, SVGElement target) {
  if (!kEnableStructuredAttrEdits) {
    return {};
  }
  const std::string sourceBefore(view.sourceText());
  const std::string_view name =
      kAttrNames[fdp.ConsumeIntegralInRange<std::size_t>(0, kAttrNames.size() - 1)];
  const std::string_view val =
      kAttrValues[fdp.ConsumeIntegralInRange<std::size_t>(0, kAttrValues.size() - 1)];
  const auto res = view.document().setElementAttribute(target, xml::XMLQualifiedNameRef(name), val);
  const bool ok = res.applied && !res.diagnostic.has_value();
  return StepOutcome{.appliedWithoutDiagnostic = ok,
                     .expectRevisionBump = ok && view.sourceText() != sourceBefore};
}

StepOutcome FuzzRemoveAttr(FuzzedDataProvider& fdp, source::SourceView& view, SVGElement target) {
  if (!kEnableStructuredAttrEdits) {
    return {};
  }
  const std::string sourceBefore(view.sourceText());
  const std::string_view name =
      kAttrNames[fdp.ConsumeIntegralInRange<std::size_t>(0, kAttrNames.size() - 1)];
  const auto res = view.document().removeElementAttribute(target, xml::XMLQualifiedNameRef(name));
  const bool ok = res.applied && !res.diagnostic.has_value();
  return StepOutcome{.appliedWithoutDiagnostic = ok,
                     .expectRevisionBump = ok && view.sourceText() != sourceBefore};
}

StepOutcome FuzzInsertChild(SVGDocument& doc, SVGElement target) {
  if (!kEnableStructuredTreeEdits || (target != doc.svgElement() && !target.isa<SVGGElement>())) {
    return {};
  }
  SVGRectElement child = SVGRectElement::Create(doc);
  (void)child.setAttribute("width", "3");
  (void)child.setAttribute("height", "3");
  const auto res = doc.insertElement(target, child);
  const bool ok = res.applied && !res.diagnostic.has_value();
  return StepOutcome{.appliedWithoutDiagnostic = ok, .expectRevisionBump = ok};
}

StepOutcome FuzzRemoveChild(SVGDocument& doc, SVGElement target) {
  if (!kEnableStructuredTreeEdits || target == doc.svgElement()) {
    return {};
  }
  const auto res = doc.removeElement(target);
  const bool ok = res.applied && !res.diagnostic.has_value();
  return StepOutcome{.appliedWithoutDiagnostic = ok, .expectRevisionBump = ok};
}

StepOutcome FuzzSetText(FuzzedDataProvider& fdp, SVGElement target) {
  if (!kEnableStructuredTextEdits || !target.isa<SVGTextElement>()) {
    return {};
  }
  const std::string_view text =
      kPlainTextValues[fdp.ConsumeIntegralInRange<std::size_t>(0, kPlainTextValues.size() - 1)];
  const bool changed = target.textContent() != text;
  const auto res = target.setTextContent(text);
  return StepOutcome{.appliedWithoutDiagnostic = res.has_value(),
                     .expectRevisionBump = res.has_value() && changed};
}

/// Whether \p doc has the content of a new parse of \p text, at any positions in the text.
bool HasContentOf(SVGDocument& doc, std::string_view text) {
  DocumentParityOptions options;
  options.checkNodePositions = false;
  options.checkPreparedRenderState = false;
  options.checkRevision = false;
  return CompareEditedDocumentToFreshParse(doc, /*beforeRevision=*/0, text, options).ok();
}

StepOutcome FuzzArbitrarySourceEdit(FuzzedDataProvider& fdp, source::SourceView& view,
                                    bool& hadArbitrarySourceEdit) {
  if (!kEnableArbitrarySourceEdits || view.sourceText().empty()) {
    return {};
  }
  const std::string sourceBefore(view.sourceText());
  const std::string pane = view.paneText();
  const std::size_t len = pane.size();
  const std::size_t start = fdp.ConsumeIntegralInRange<std::size_t>(0, len);
  const std::size_t maxEnd = std::min(len, start + 24);
  const std::size_t end = fdp.ConsumeIntegralInRange<std::size_t>(start, maxEnd);
  const std::string_view rep =
      kSourceSnippets[fdp.ConsumeIntegralInRange<std::size_t>(0, kSourceSnippets.size() - 1)];
  const auto res = view.applyEdit(source::SourceEdit{
      .start = start,
      .end = end,
      .replacement = std::string(rep),
  });
  hadArbitrarySourceEdit = true;
  const bool ok = res.accepted && !res.diagnostic.has_value() && view.hasCleanSourceProjection();
  // Text that means the same, such as one more space in a tag, may keep the revision.
  return StepOutcome{.appliedWithoutDiagnostic = ok,
                     .expectRevisionBump = ok && view.sourceText() != sourceBefore &&
                                           !HasContentOf(view.document(), sourceBefore)};
}

bool ApplyFuzzTypedGeometrySetter(FuzzedDataProvider& fdp, SVGElement target, uint8_t choice) {
  switch (choice) {
    case 0:
      if (!target.isa<SVGRectElement>()) {
        return false;
      }
      target.cast<SVGRectElement>().setX(
          Lengthd(fdp.ConsumeIntegralInRange<int>(0, 20), Lengthd::Unit::None));
      return true;
    case 1:
      if (!target.isa<SVGRectElement>()) {
        return false;
      }
      target.cast<SVGRectElement>().setWidth(
          Lengthd(fdp.ConsumeIntegralInRange<int>(1, 20), Lengthd::Unit::None));
      return true;
    case 2:
      if (!target.isa<SVGCircleElement>()) {
        return false;
      }
      target.cast<SVGCircleElement>().setCx(
          Lengthd(fdp.ConsumeIntegralInRange<int>(0, 20), Lengthd::Unit::None));
      return true;
    default:
      if (!target.isa<SVGCircleElement>()) {
        return false;
      }
      target.cast<SVGCircleElement>().setR(
          Lengthd(fdp.ConsumeIntegralInRange<int>(1, 10), Lengthd::Unit::None));
      return true;
  }
}

StepOutcome FuzzTypedSetter(FuzzedDataProvider& fdp, source::SourceView& view, SVGElement target) {
  const std::string sourceBefore(view.sourceText());
  const uint8_t choice = fdp.ConsumeIntegralInRange<uint8_t>(0, 6);
  if (choice <= 3) {
    if (!ApplyFuzzTypedGeometrySetter(fdp, target, choice)) {
      return {};
    }
  } else if (choice == 4) {
    if (!target.isa<SVGGraphicsElement>()) {
      return {};
    }
    target.cast<SVGGraphicsElement>().setTransform(Transform2d::Translate(
        fdp.ConsumeIntegralInRange<int>(-5, 5), fdp.ConsumeIntegralInRange<int>(-5, 5)));
  } else if (choice == 5) {
    target.setClassName(fdp.ConsumeBool() ? "cls" : "alt");
  } else {
    target.setStyle(fdp.ConsumeBool() ? "opacity: 0.5" : "fill: blue");
  }
  const bool changed = view.sourceText() != sourceBefore;
  return StepOutcome{.appliedWithoutDiagnostic = true, .expectRevisionBump = changed};
}

StepOutcome FuzzOptionalGates(FuzzedDataProvider& fdp, source::SourceView& view,
                              SVGElement target) {
  SVGDocument& doc = view.document();
  if (kEnableElementMovesWithTrivia && target != doc.svgElement() && fdp.ConsumeBool()) {
    const std::string sourceBefore(view.sourceText());
    const bool alreadyLast =
        target.parentElement() == doc.svgElement() && !target.nextSibling().has_value();
    (void)doc.svgElement().appendChild(target);
    const bool changed = !alreadyLast || view.sourceText() != sourceBefore;
    return StepOutcome{.appliedWithoutDiagnostic = true, .expectRevisionBump = changed};
  }
  if (kEnableTypedSetters && fdp.ConsumeBool()) {
    return FuzzTypedSetter(fdp, view, target);
  }
  if (kEnableRawXmlNodeEdits) {
    if (auto node = doc.xmlDocument().root().firstChild()) {
      const std::string sourceBefore(view.sourceText());
      node->setAttribute("opacity", "0.7");
      return StepOutcome{.appliedWithoutDiagnostic = true,
                         .expectRevisionBump = view.sourceText() != sourceBefore};
    }
  }
  return {};
}

void AssertRefusedDomEditUnchanged(SVGDocument& doc, std::string_view currentSource,
                                   const std::string& sourceBefore, std::uint64_t revisionBefore,
                                   const std::vector<SVGElement>& elementsBefore,
                                   std::string_view label) {
  if (currentSource != sourceBefore || doc.handle()->revision() != revisionBefore ||
      CollectElements(doc) != elementsBefore) {
    std::cerr << "Refused DOM edit mutated state: " << label << '\n';
    std::abort();
  }
}

void FuzzRefusedDomEdits(FuzzedDataProvider& fdp, source::SourceView& view, SVGElement target) {
  SVGDocument& doc = view.document();
  const std::string sourceBefore(view.sourceText());
  const std::uint64_t revisionBefore = doc.handle()->revision();
  const std::vector<SVGElement> elementsBefore = CollectElements(doc);
  const uint8_t kind = fdp.ConsumeIntegralInRange<uint8_t>(0, 3);
  if (kind == 0) {
    const auto created = SVGElement::CreateElement(doc, "1invalid");
    if (created.has_value()) {
      std::abort();
    }
    AssertRefusedDomEditUnchanged(doc, view.sourceText(), sourceBefore, revisionBefore,
                                  elementsBefore, "CreateElement");
  } else if (kind == 1) {
    const auto cycle = target.appendChild(doc.svgElement());
    if (cycle.has_value()) {
      std::abort();
    }
    AssertRefusedDomEditUnchanged(doc, view.sourceText(), sourceBefore, revisionBefore,
                                  elementsBefore, "appendChild(root)");
  } else if (kind == 2) {
    SVGDocument other;
    SVGElement foreign = SVGRectElement::Create(other);
    const std::uint64_t otherRevisionBefore = other.handle()->revision();
    const std::vector<SVGElement> otherElementsBefore = CollectElements(other);
    const auto wrongDoc = target.appendChild(foreign);
    if (wrongDoc.has_value()) {
      std::abort();
    }
    AssertRefusedDomEditUnchanged(doc, view.sourceText(), sourceBefore, revisionBefore,
                                  elementsBefore, "appendChild(foreign)");
    AssertRefusedDomEditUnchanged(other, "", "", otherRevisionBefore, otherElementsBefore,
                                  "appendChild(foreign:other)");
  } else {
    SVGElement detached = SVGRectElement::Create(doc);
    const auto missing = target.removeChild(detached);
    if (missing.has_value()) {
      std::abort();
    }
    AssertRefusedDomEditUnchanged(doc, view.sourceText(), sourceBefore, revisionBefore,
                                  elementsBefore, "removeChild(detached)");
  }
}

StepOutcome DispatchFuzzOp(uint8_t op, FuzzedDataProvider& fdp, source::SourceView& view,
                           SVGElement target, bool& hadArbitrarySourceEdit) {
  SVGDocument& doc = view.document();
  switch (op) {
    case 0: return FuzzSetAttr(fdp, view, target);
    case 1: return FuzzRemoveAttr(fdp, view, target);
    case 2: return FuzzInsertChild(doc, target);
    case 3: return FuzzRemoveChild(doc, target);
    case 4: return FuzzSetText(fdp, target);
    case 5: return FuzzArbitrarySourceEdit(fdp, view, hadArbitrarySourceEdit);
    case 6: FuzzRefusedDomEdits(fdp, view, target); return {};
    default: return FuzzOptionalGates(fdp, view, target);
  }
}

/// Stop unless \p condition holds.
void Require(bool condition, std::string_view label) {
  if (!condition) {
    std::cerr << "Check failed: " << label << '\n';
    std::abort();
  }
}

/// Check that \p view has the document of a new parse of its text.
void RequireParity(source::SourceView& view, std::uint64_t revisionBefore) {
  DocumentParityOptions options;
  options.checkPreparedRenderState = false;
  options.checkRevision = false;
  const ParityReport report = CompareEditedDocumentToFreshParse(view.document(), revisionBefore,
                                                                view.sourceText(), options);
  if (!report.ok()) {
    std::cerr << report << '\n';
    std::abort();
  }
}

void RunStep(FuzzedDataProvider& fdp, source::SourceView& view, bool& hadArbitrarySourceEdit) {
  if (view.sourceText().size() > kMaxSourceBytes) {
    return;
  }

  SVGDocument& doc = view.document();
  const std::vector<SVGElement> elements = CollectElements(doc);
  if (elements.empty()) {
    return;
  }

  const uint8_t op = fdp.ConsumeIntegralInRange<uint8_t>(0, 7);
  SVGElement target = elements[fdp.ConsumeIntegralInRange<std::size_t>(0, elements.size() - 1)];
  const std::uint64_t beforeRevision = doc.handle()->revision();
  const StepOutcome outcome = DispatchFuzzOp(op, fdp, view, target, hadArbitrarySourceEdit);

  Require(view.verifyLengthSumsForTesting(), "the lengths of the nodes do not add up");
  if (view.hasDrafts()) {
    RequireParity(view, beforeRevision);
    return;
  }
  if (!outcome.appliedWithoutDiagnostic) {
    return;
  }
  if (hadArbitrarySourceEdit && !kEnableParityAfterArbitrarySourceEdits) {
    return;
  }

  DocumentParityOptions opts;
  opts.checkPreparedRenderState = false;  // Keep per-step fuzz throughput high.
  opts.checkRevision = outcome.expectRevisionBump;
  const ParityReport report =
      CompareEditedDocumentToFreshParse(doc, beforeRevision, view.sourceText(), opts);
  if (!report.ok()) {
    std::cerr << report << '\n';
    std::abort();
  }
}

/// Type a comment into the source pane behind the start tag of the root.
source::SourceEditResult TypeComment(source::SourceView& view, std::size_t size) {
  const std::size_t start = view.paneText().find('>') + 1;
  return view.applyEdit(source::SourceEdit{
      .start = start,
      .end = start,
      .replacement = "<!--" + std::string(size - 7, 'c') + "-->",
  });
}

/// An edit may fill the source up to its maximum size. One more byte stays typed text that is not
/// in the document, until bytes are removed.
void ExerciseSourceSizeLimit(FuzzedDataProvider& fdp) {
  const std::string_view seed =
      kSeedDocuments[fdp.ConsumeIntegralInRange<std::size_t>(0, kSeedDocuments.size() - 1)];
  const std::size_t space = fdp.ConsumeIntegralInRange<std::size_t>(7, 512);
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  source::SourceView::Options options;
  options.maximumSourceSize = seed.size() + space;
  auto opened = source::SourceView::Open(seed, warnings, options);
  Require(!opened.hasError(), "the seed does not open");
  source::SourceView view = std::move(opened.result());
  const std::uint64_t revisionBefore = view.document().handle()->revision();

  Require(TypeComment(view, space).accepted, "an edit up to the limit is not accepted");
  Require(view.sourceText().size() == options.maximumSourceSize, "the source has another size");
  RequireParity(view, revisionBefore);

  const std::string full(view.sourceText());
  const std::size_t position = fdp.ConsumeIntegralInRange<std::size_t>(0, full.size());
  const source::SourceEditResult over = view.applyEdit(source::SourceEdit{
      .start = position,
      .end = position,
      .replacement = " ",
  });
  Require(!over.accepted && over.keptAsDraft && over.limitExceeded, "a byte over it is accepted");
  Require(view.sourceText() == full, "a refused byte changed the source");
  Require(view.paneText().size() == full.size() + 1, "the typed byte is lost");
  Require(view.hasLimitError(), "the view reports no limit error");
  RequireParity(view, revisionBefore);

  (void)view.applyEdit(source::SourceEdit{.start = position, .end = position + 1});
  Require(view.sourceText() == full && view.paneText() == full, "the text is not restored");
  Require(view.hasCleanSourceProjection() && !view.hasLimitError(), "a draft is left");
  RequireParity(view, revisionBefore);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 2 || size > 4096) {
    return 0;
  }

  constexpr std::string_view kSourceSizeMarker = "source-size-limit";
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  if (input.starts_with(kSourceSizeMarker)) {
    FuzzedDataProvider limitData(data + kSourceSizeMarker.size(), size - kSourceSizeMarker.size());
    ExerciseSourceSizeLimit(limitData);
    return 0;
  }

  FuzzedDataProvider fdp(data, size);
  const std::string_view seed =
      kSeedDocuments[fdp.ConsumeIntegralInRange<std::size_t>(0, kSeedDocuments.size() - 1)];

  ParseWarningSink warnings = ParseWarningSink::Disabled();
  source::SourceView::Options viewOpts;
  viewOpts.parseOptions.maximumTreeNodes = 256;
  viewOpts.parseOptions.maximumTreeDepth = 32;
  auto opened = source::SourceView::Open(seed, warnings, viewOpts);
  if (opened.hasError()) {
    return 0;
  }

  source::SourceView view = std::move(opened.result());
  view.document().setCanvasSize(16, 16);

  const std::size_t steps = fdp.ConsumeIntegralInRange<std::size_t>(1, kMaxSteps);
  bool hadArbitrarySourceEdit = false;
  for (std::size_t i = 0; i < steps && fdp.remaining_bytes() > 0; ++i) {
    RunStep(fdp, view, hadArbitrarySourceEdit);
  }
  return 0;
}

}  // namespace donner::svg::tests
