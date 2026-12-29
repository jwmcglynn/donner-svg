/// @file
/// Time to remove or insert the children of a `<text>` element one by one.
///
/// Usage:
/// ```
/// bazel run -c opt //donner/benchmarks:many_children_perf_bench
/// ```
///
/// The `<text>` has n `<tspan>` children with 10 bytes of text each. Each operation runs on a
/// document that was parsed from source and on one that was built through the DOM and never had a
/// source text, both with and without an open \ref donner::svg::source::SourceView. Each `RESULT`
/// line has the time of all n operations for each n, and how much longer they take each time that n
/// doubles: about 2 if the time of one operation does not depend on n, and about 4 if it grows with
/// n. The time to create the document, to open the view and to release held handles is not
/// included. Nothing fails if an operation is slow.
///
/// All limits have their default values. An element with more children than
/// \ref donner::svg::parser::SVGParser::kDefaultMaximumContentProjectionChunks has no text of its
/// own, so the largest cases start or end behind that limit.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/source/SourceView.h"

namespace {

using donner::ParseWarningSink;
using donner::svg::SVGDocument;
using donner::svg::SVGElement;
using donner::svg::SVGTextElement;
using donner::svg::SVGTSpanElement;
using donner::svg::parser::SVGParser;
using donner::svg::source::SourceView;

using Clock = std::chrono::steady_clock;

constexpr std::array<std::size_t, 4> kChildCounts = {1000, 2000, 4000, 8000};

constexpr std::string_view kChildText = "0123456789";

/// A document and the view that is open on it, if there is one.
struct Scene {
  SVGDocument document;
  std::optional<SourceView> view;
};

SVGTSpanElement CreateChild(SVGDocument& document) {
  SVGTSpanElement child = SVGTSpanElement::Create(document);
  (void)child.setTextContent(kChildText);
  return child;
}

std::optional<Scene> ParseScene(std::size_t childCount, bool withView) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg"><text>)";
  for (std::size_t i = 0; i < childCount; ++i) {
    source += "<tspan>";
    source += kChildText;
    source += "</tspan>";
  }
  source += "</text></svg>";

  ParseWarningSink warnings = ParseWarningSink::Disabled();
  if (withView) {
    auto opened = SourceView::Open(source, warnings);
    if (opened.hasError()) {
      return std::nullopt;
    }
    SourceView view = std::move(opened).result();
    SVGDocument document = view.document();
    return Scene{.document = std::move(document), .view = std::move(view)};
  }
  auto parsed = SVGParser::ParseSVG(source, warnings);
  if (parsed.hasError()) {
    return std::nullopt;
  }
  return Scene{.document = std::move(parsed).result(), .view = std::nullopt};
}

std::optional<Scene> BuildScene(std::size_t childCount, bool withView) {
  Scene scene;
  SVGTextElement text = SVGTextElement::Create(scene.document);
  for (std::size_t i = 0; i < childCount; ++i) {
    (void)text.appendChild(CreateChild(scene.document));
  }
  (void)scene.document.svgElement().appendChild(text);
  if (withView) {
    auto attached = SourceView::Attach(scene.document);
    if (!attached.has_value()) {
      return std::nullopt;
    }
    scene.view = std::move(*attached);
  }
  return scene;
}

std::vector<SVGElement> ChildrenOf(const SVGElement& element) {
  std::vector<SVGElement> result;
  for (std::optional<SVGElement> child = element.firstChild(); child;
       child = child->nextSibling()) {
    result.push_back(*child);
  }
  return result;
}

double Milliseconds(Clock::duration duration) {
  return std::chrono::duration<double, std::milli>(duration).count();
}

double RemoveAll(SVGDocument& /*document*/, SVGElement& text, std::size_t /*childCount*/) {
  const Clock::time_point start = Clock::now();
  while (std::optional<SVGElement> child = text.firstChild()) {
    child->remove();
  }
  return Milliseconds(Clock::now() - start);
}

double RemoveAllHeld(SVGDocument& /*document*/, SVGElement& text, std::size_t /*childCount*/) {
  std::vector<SVGElement> children = ChildrenOf(text);
  const Clock::time_point start = Clock::now();
  for (SVGElement& child : children) {
    child.remove();
  }
  return Milliseconds(Clock::now() - start);
}

/// Insert as many children as there are, all in front of the one in the middle.
double InsertInTheMiddle(SVGDocument& document, SVGElement& text, std::size_t childCount) {
  const std::optional<SVGElement> middle = ChildrenOf(text)[childCount / 2];
  const Clock::time_point start = Clock::now();
  for (std::size_t i = 0; i < childCount; ++i) {
    (void)text.insertBefore(CreateChild(document), middle);
  }
  return Milliseconds(Clock::now() - start);
}

struct Operation {
  std::string_view name;
  double (*run)(SVGDocument& document, SVGElement& text, std::size_t childCount);
};

constexpr std::array<Operation, 3> kOperations = {{
    {"remove_all", &RemoveAll},
    {"remove_all_handles_held", &RemoveAllHeld},
    {"insert_in_the_middle", &InsertInTheMiddle},
}};

struct DocumentKind {
  std::string_view name;
  std::optional<Scene> (*create)(std::size_t childCount, bool withView);
};

constexpr std::array<DocumentKind, 2> kDocumentKinds = {{
    {"parsed", &ParseScene},
    {"built", &BuildScene},
}};

/// Time of all operations of one kind, or nothing if there is no document for them.
std::optional<double> Measure(const Operation& operation, const DocumentKind& kind, bool withView,
                              std::size_t childCount) {
  std::optional<Scene> scene = kind.create(childCount, withView);
  std::optional<SVGElement> text =
      scene ? scene->document.querySelector("text") : std::optional<SVGElement>();
  if (!text) {
    return std::nullopt;
  }
  return operation.run(scene->document, *text, childCount);
}

void PrintCase(const Operation& operation, const DocumentKind& kind, bool withView) {
  std::printf("RESULT case=%.*s document=%.*s view=%s", static_cast<int>(operation.name.size()),
              operation.name.data(), static_cast<int>(kind.name.size()), kind.name.data(),
              withView ? "open" : "none");
  std::string quotients;
  std::optional<double> previous;
  for (const std::size_t childCount : kChildCounts) {
    const std::optional<double> time = Measure(operation, kind, withView, childCount);
    if (!time) {
      std::printf(" n%zu_ms=unavailable", childCount);
    } else {
      std::printf(" n%zu_ms=%.3f", childCount, *time);
    }
    if (time && previous && *previous > 0) {
      std::array<char, 64> quotient = {};
      std::snprintf(quotient.data(), quotient.size(), " n%zu_growth=%.2f", childCount,
                    *time / *previous);
      quotients += quotient.data();
    }
    previous = time;
  }
  std::printf("%s\n", quotients.c_str());
  std::fflush(stdout);
}

}  // namespace

int main() {
  for (const DocumentKind& kind : kDocumentKinds) {
    for (const bool withView : {false, true}) {
      for (const Operation& operation : kOperations) {
        PrintCase(operation, kind, withView);
      }
    }
  }
  return 0;
}
