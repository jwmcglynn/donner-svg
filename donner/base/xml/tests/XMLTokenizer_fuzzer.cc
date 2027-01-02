#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/tests/Runfiles.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLTokenizer.h"

namespace donner::xml {
namespace {

class BitStream {
public:
  BitStream(const uint8_t* data, std::size_t size) : data_(data), size_(size) {}

  uint8_t consumeBits(int count) {
    uint8_t value = 0;
    for (int i = 0; i < count; ++i) {
      if (bitOffset_ < size_ * 8) {
        const uint8_t byte = data_[bitOffset_ / 8];
        value |= static_cast<uint8_t>(((byte >> (bitOffset_ % 8)) & 1) << i);
      }
      ++bitOffset_;
    }
    return value;
  }

private:
  const uint8_t* data_;
  std::size_t size_;
  std::size_t bitOffset_ = 0;
};

/// Prints the \p expectation that does not hold, then aborts.
[[noreturn]] void FuzzInvariantFailed(const char* expectation) {
  std::fprintf(stderr, "xml tokenizer fuzzer: expected %s\n", expectation);
  std::abort();
}

/// Reads `xml_tokenizer_corpus/basic.svg` once so the fuzzer can assert that the corpus seed is
/// tokenized from its first byte rather than sliced by control-byte parsing.
const std::string& BasicSvgSeed() {
  static const std::string bytes = [] {
    const std::string path =
        Runfiles::instance().Rlocation("donner/base/xml/tests/xml_tokenizer_corpus/basic.svg");
    std::ifstream file(path, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (content.empty()) {
      FuzzInvariantFailed("to read xml_tokenizer_corpus/basic.svg");
    }
    return content;
  }();
  return bytes;
}

/// Aborts if \p fullInput is `basic.svg` and was not tokenized from byte 0 starting with its XML
/// declaration.
void CheckBasicSvgTokenized(std::string_view fullInput, std::string_view source,
                            const std::optional<XMLToken>& firstToken) {
  if (fullInput != BasicSvgSeed()) {
    return;
  }
  if (source != fullInput || !firstToken.has_value() ||
      firstToken->type != XMLTokenType::XmlDeclaration || firstToken->range.start.offset != 0 ||
      firstToken->text(source) != "<?xml version=\"1.0\"?>") {
    FuzzInvariantFailed("the first token of basic.svg to be its XML declaration at offset 0");
  }
}

std::string_view PickAttributeName(BitStream& bits) {
  static constexpr std::array<std::string_view, 8> kAttributeNames = {
      "fill", "x", "href", "id", "transform", "d", "xmlns:xlink", "style",
  };
  return kAttributeNames[bits.consumeBits(3) % kAttributeNames.size()];
}

/// Validates that \p token advances \p previousEnd without gaps and stays within \p source.
std::string_view CheckTokenBounds(const XMLToken& token, std::string_view source,
                                  std::size_t& previousEnd) {
  if (!token.range.start.offset || !token.range.end.offset) {
    FuzzInvariantFailed("each token to have a start and an end offset");
  }
  const std::size_t start = token.range.start.offset.value();
  const std::size_t end = token.range.end.offset.value();
  if (start > end || start != previousEnd || end > source.size()) {
    FuzzInvariantFailed(
        "each token to start at the end of the one before and to end in the source");
  }
  previousEnd = end;
  const std::string_view text = token.text(source);
  if (text.size() != end - start) {
    FuzzInvariantFailed("the text of a token to be as long as its range");
  }
  return text;
}

struct SplitFuzzerInput {
  BitStream bits;
  std::string_view source;
};

/// Splits raw fuzzer bytes into optional control bits and the XML source to tokenize. Inputs
/// starting with `<` are real XML/SVG documents and are tokenized from byte 0 with no control
/// prefix; other inputs use byte 0 as a control-byte count.
SplitFuzzerInput SplitInput(const uint8_t* data, std::size_t size) {
  if (data[0] == '<') {
    return {BitStream(nullptr, 0), std::string_view(reinterpret_cast<const char*>(data), size)};
  }
  const std::size_t controlSize = data[0] % size;
  const std::size_t availableControlSize = std::min<std::size_t>(controlSize, size - 1);
  const char* sourceData = reinterpret_cast<const char*>(data + 1 + availableControlSize);
  const std::size_t sourceSize = size - 1 - availableControlSize;
  return {BitStream(data + 1, availableControlSize), std::string_view(sourceData, sourceSize)};
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }

  const std::string_view fullInput(reinterpret_cast<const char*>(data), size);
  SplitFuzzerInput split = SplitInput(data, size);
  BitStream& bits = split.bits;
  const std::string_view source = split.source;

  std::vector<FileOffset> elementStartOffsets;
  std::vector<XMLToken> recordedTokens;
  std::optional<XMLToken> firstToken;
  std::size_t previousEnd = 0;

  Tokenize(source, [&](XMLToken token) {
    if (!firstToken.has_value()) {
      firstToken = token;
    }
    const std::string_view text = CheckTokenBounds(token, source, previousEnd);

    if (token.type == XMLTokenType::TagOpen && text == "<") {
      elementStartOffsets.push_back(token.range.start);
    }

    const uint8_t action = bits.consumeBits(2);
    if ((action & 1) != 0) {
      recordedTokens.push_back(token);
    }
    if ((action & 2) != 0 && !elementStartOffsets.empty()) {
      const std::size_t index = bits.consumeBits(6) % elementStartOffsets.size();
      const XMLQualifiedNameRef attrName(PickAttributeName(bits));
      (void)XMLParser::GetAttributeLocation(source, elementStartOffsets[index], attrName);
    }
  });
  if (previousEnd != source.size()) {
    FuzzInvariantFailed("the tokens to cover the whole source");
  }
  CheckBasicSvgTokenized(fullInput, source, firstToken);

  (void)recordedTokens;
  return 0;
}

}  // namespace donner::xml
