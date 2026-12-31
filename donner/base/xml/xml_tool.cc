#include <iostream>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

#include "donner/base/FileUtils.h"
#include "donner/base/TerminalEscape.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"

namespace donner::xml {

void DumpTree(const XMLNode& root, std::ostream& output, int initialDepth) {
  struct Frame {
    XMLNode node;
    int depth = 0;
  };
  std::vector<Frame> stack;
  stack.push_back(Frame{root, initialDepth});
  std::ostringstream tagName;

  while (!stack.empty()) {
    const Frame frame = std::move(stack.back());
    stack.pop_back();
    for (int i = 0; i < frame.depth; ++i) {
      output << "  ";
    }

    tagName.str("");
    tagName.clear();
    tagName << frame.node.tagName();
    output << frame.node.type() << ": " << EscapeTerminalText(tagName.str()) << '\n';

    // INVARIANT: Push right-to-left so popping preserves pre-order document traversal.
    for (std::optional<XMLNode> child = frame.node.lastChild(); child.has_value();
         child = child->previousSibling()) {
      stack.push_back(Frame{*child, frame.depth + 1});
    }
  }
}

}  // namespace donner::xml

int main(int argc, char* argv[]) {
  if (argc != 2) {
    std::cerr << "Unexpected arg count.\n";
    std::cerr << "USAGE: xml_tool <filename>\n";
    return 1;
  }

  const size_t maximumInputSize = donner::xml::XMLParser::Options().maximumInputSize;
  auto fileResult = donner::ReadFileBounded(argv[1], maximumInputSize);
  const auto* fileData = std::get_if<std::string>(&fileResult);
  if (fileData == nullptr) {
    std::cerr << donner::FileReadErrorMessage(std::get<donner::FileReadError>(fileResult)) << ": "
              << donner::EscapeTerminalText(argv[1]) << "\n";
    return 2;
  }

  auto maybeResult = donner::xml::XMLParser::Parse(*fileData);
  if (maybeResult.hasError()) {
    const auto& e = maybeResult.error();
    std::ostringstream diagnostic;
    diagnostic << e;
    std::cerr << "Parse Error " << donner::EscapeTerminalText(diagnostic.str()) << "\n";
    return 3;
  }

  std::cout << "Parsed successfully.\n";

  std::cout << "Tree:\n";
  donner::xml::DumpTree(maybeResult.result().root(), std::cout, 0);
  return 0;
}
