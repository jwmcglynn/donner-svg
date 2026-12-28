#include "donner/base/xml/internal/DoctypeScanner.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace donner::xml::internal {

using testing::AllOf;
using testing::Each;
using testing::ElementsAre;
using testing::Field;
using testing::Le;
using testing::SizeIs;

void PrintTo(const DoctypeToken& token, std::ostream* os) {
  *os << "type " << static_cast<int>(token.type) << " [" << token.start << ", " << token.end << ")";
}

namespace {

/// Source text that counts how many characters are read from it.
class CountingSource {
public:
  explicit CountingSource(std::string_view text) : text_(text) {}

  char operator[](std::size_t pos) const {
    ++reads_;
    return text_[pos];
  }

  std::size_t reads() const { return reads_; }

private:
  std::string_view text_;
  mutable std::size_t reads_ = 0;
};

bool IsLastToken(DoctypeTokenType type) {
  return type != DoctypeTokenType::SubsetStart && type != DoctypeTokenType::Declaration;
}

template <typename CharSource>
std::vector<DoctypeToken> ScanAll(const CharSource& source, std::size_t size) {
  DoctypeScanner scanner(source, size);
  std::vector<DoctypeToken> tokens;
  do {
    tokens.push_back(scanner.next());
  } while (!IsLastToken(tokens.back().type));
  return tokens;
}

std::string Repeat(std::string_view text, std::size_t count) {
  std::string result;
  for (std::size_t i = 0; i < count; ++i) {
    result += text;
  }
  return result;
}

auto TokenIs(DoctypeTokenType type, std::size_t start, std::size_t end) {
  return AllOf(Field("type", &DoctypeToken::type, type),
               Field("start", &DoctypeToken::start, start), Field("end", &DoctypeToken::end, end));
}

using T = DoctypeTokenType;

}  // namespace

/// @test The scanner returns the start of the subset, its declarations and the end of the DOCTYPE.
TEST(DoctypeScanner, Tokens) {
  const std::string_view source = R"( a [<!-- ]> --><!ENTITY b "]>">%c;<?d ]> ?>] ><a/>)";
  EXPECT_THAT(ScanAll(source, source.size()),
              ElementsAre(TokenIs(T::SubsetStart, 3, 4), TokenIs(T::Declaration, 15, 31),
                          TokenIs(T::End, 45, 46)));
}

/// @test The scanner reads each character a bounded number of times, also if the text has many
/// constructs that are not closed.
TEST(DoctypeScanner, WorkIsLinear) {
  constexpr std::size_t kCount = 5000;
  constexpr std::size_t kMaxReadsPerCharacter = 8;

  for (const std::string_view unit :
       {"<!-- a -->",   "<!--",      "<!-- - -- ", "<?a ?>", "<?", "<? ? ", "<!ENTITY a 'b'>",
        "<!ENTITY a '", "<!ENTITY ", "<!",         "<![",    "<",  "[",     "]",
        "[]",           "'",         "\"",         "%a;",    "-",  ">"}) {
    for (const std::string_view prefix : {" a [", " a ", " a SYSTEM 'b' [", " a SYSTEM '"}) {
      SCOPED_TRACE(testing::Message() << "prefix: " << prefix << " unit: " << unit);
      const std::string text = std::string(prefix) + Repeat(unit, kCount);
      const CountingSource source(text);
      const std::vector<DoctypeToken> tokens = ScanAll(source, text.size());
      EXPECT_THAT(source.reads(), Le(kMaxReadsPerCharacter * text.size()));
      EXPECT_THAT(tokens, SizeIs(Le(kCount + 2)));
      EXPECT_THAT(tokens, Each(Field("end", &DoctypeToken::end, Le(text.size()))));
    }
  }
}

}  // namespace donner::xml::internal
