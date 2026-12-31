#include <iostream>
#include <sstream>
#include <utility>
#include <vector>

#include "donner/base/FileUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/TerminalEscape.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::svg {

void DumpTree(SVGElement root, int initialDepth) {
  struct Frame {
    SVGElement element;
    int depth = 0;
  };
  std::vector<Frame> stack;
  stack.push_back(Frame{root, initialDepth});

  while (!stack.empty()) {
    const Frame frame = std::move(stack.back());
    stack.pop_back();
    for (int i = 0; i < frame.depth; ++i) {
      std::cout << "  ";
    }

    std::cout << frame.element.type() << ", id: '" << EscapeTerminalText(frame.element.id()) << "'";
    if (frame.element.type() == ElementType::SVG) {
      if (auto viewBox = frame.element.cast<SVGSVGElement>().viewBox()) {
        std::cout << ", viewBox: " << *viewBox;
      }
    }
    std::cout << "\n";

    // INVARIANT: Push right-to-left so popping preserves pre-order document traversal.
    for (auto elm = frame.element.lastChild(); elm; elm = elm->previousSibling()) {
      stack.push_back(Frame{elm.value(), frame.depth + 1});
    }
  }
}

}  // namespace donner::svg

int main(int argc, char* argv[]) {
  if (argc != 2) {
    std::cerr << "Unexpected arg count.\n";
    std::cerr << "USAGE: svg_parser_tool <filename>\n";
    return 1;
  }

  auto fileResult =
      donner::ReadFileBounded(argv[1], donner::svg::parser::SVGParser::kDefaultMaximumInputSize);
  const auto* fileData = std::get_if<std::string>(&fileResult);
  if (fileData == nullptr) {
    std::cerr << donner::FileReadErrorMessage(std::get<donner::FileReadError>(fileResult)) << ": "
              << donner::EscapeTerminalText(argv[1]) << "\n";
    return 2;
  }

  donner::ParseWarningSink warnings;
  auto maybeResult = donner::svg::parser::SVGParser::ParseSVG(*fileData, warnings);
  if (maybeResult.hasError()) {
    const auto& e = maybeResult.error();
    std::ostringstream diagnostic;
    diagnostic << e;
    std::cerr << "Parse Error " << donner::EscapeTerminalText(diagnostic.str()) << "\n";
    return 3;
  }

  std::cout << "Parsed successfully.\n";

  if (warnings.hasWarnings()) {
    std::cout << "Warnings:\n";
    for (auto& w : warnings.warnings()) {
      std::ostringstream diagnostic;
      diagnostic << w;
      std::cout << "  " << donner::EscapeTerminalText(diagnostic.str()) << "\n";
    }
  }

  std::cout << "Tree:\n";
  DumpTree(maybeResult.result().svgElement(), 0);
  return 0;
}
