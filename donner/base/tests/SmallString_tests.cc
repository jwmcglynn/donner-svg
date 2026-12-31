#include "donner/base/SmallString.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <string_view>

namespace donner {
namespace {

using testing::Eq;
using testing::IsEmpty;

TEST(SmallStringTest, DefaultAndInlineOperationsRemainNulTerminated) {
  SmallString<8> s;
  EXPECT_THAT(s, IsEmpty());
  EXPECT_THAT(s.size(), Eq(0u));
  EXPECT_THAT(s.capacity(), Eq(8u));
  EXPECT_FALSE(s.isHeapAllocated());
  EXPECT_THAT(s.c_str()[0], Eq('\0'));

  s.append("abcd");
  s += 'e';
  s.append("fgh");
  EXPECT_THAT(s.view(), Eq("abcdefgh"));
  EXPECT_THAT(std::strlen(s.c_str()), Eq(8u));
  EXPECT_FALSE(s.isHeapAllocated());
  EXPECT_THAT(s.toRcString(), Eq("abcdefgh"));
}

TEST(SmallStringTest, SpillsAcrossInlineBoundaryAndPreservesNulTermination) {
  SmallString<4> s;
  s.append("123");
  EXPECT_FALSE(s.isHeapAllocated());
  s.push_back('4');
  EXPECT_FALSE(s.isHeapAllocated());
  s.push_back('5');
  EXPECT_TRUE(s.isHeapAllocated());
  EXPECT_THAT(s.view(), Eq("12345"));
  EXPECT_THAT(s.c_str()[5], Eq('\0'));

  s.append("67890abcdef");
  EXPECT_THAT(s.view(), Eq("1234567890abcdef"));
  EXPECT_THAT(std::strlen(s.c_str()), Eq(s.size()));
  EXPECT_THAT(s.toRcString(), Eq("1234567890abcdef"));

  s.pop_back();
  EXPECT_THAT(s.view(), Eq("1234567890abcde"));
  EXPECT_THAT(s.c_str()[s.size()], Eq('\0'));

  s.resize(3);
  EXPECT_THAT(s.view(), Eq("123"));
  EXPECT_THAT(s.c_str()[3], Eq('\0'));

  s.resize(6, 'z');
  EXPECT_THAT(s.view(), Eq("123zzz"));
  EXPECT_THAT(s.c_str()[6], Eq('\0'));
}

TEST(SmallStringTest, HandlesSelfAliasingCopyMoveAndAssign) {
  SmallString<6> s("abc");
  s.append(s.view());
  EXPECT_THAT(s.view(), Eq("abcabc"));
  EXPECT_FALSE(s.isHeapAllocated());

  // Self-append across the inline-to-heap boundary.
  s.append(s.view());
  EXPECT_TRUE(s.isHeapAllocated());
  EXPECT_THAT(s.view(), Eq("abcabcabcabc"));

  // Self-assign from interior substring.
  s.assign(s.view().substr(3, 4));
  EXPECT_THAT(s.view(), Eq("abca"));

  SmallString<6> copy(s);
  EXPECT_THAT(copy.view(), Eq("abca"));
  SmallString<6>& selfRef = copy;
  copy = selfRef;
  EXPECT_THAT(copy.view(), Eq("abca"));

  SmallString<6> moved(std::move(copy));
  EXPECT_THAT(moved.view(), Eq("abca"));
  EXPECT_THAT(copy.size(), Eq(0u));
  EXPECT_THAT(copy.c_str()[0], Eq('\0'));
}

TEST(SmallStringTest, ConvertsCleanlyToLongAndShortRcString) {
  SmallString<64> shortStr("hello world");
  const RcString shortRc = shortStr.toRcString();
  EXPECT_THAT(std::string_view(shortRc), Eq("hello world"));

  SmallString<64> longStr("0123456789abcdef0123456789abcdef0123456789abcdef");
  const RcString longRc = longStr.toRcString();
  EXPECT_THAT(std::string_view(longRc), Eq(longStr.view()));
  EXPECT_THAT(longStr.c_str()[longStr.size()], Eq('\0'));
}

TEST(SmallStringTest, HandlesNullptrAssignReserveResizeZeroAndComparisons) {
  SmallString<8> fromNull(static_cast<const char*>(nullptr));
  EXPECT_TRUE(fromNull.empty());
  EXPECT_THAT(fromNull.c_str()[0], Eq('\0'));

  fromNull = std::string_view("hello");
  fromNull.append("!!!", 0);
  EXPECT_THAT(fromNull.view(), Eq("hello"));
  EXPECT_THAT(fromNull[1], Eq('e'));
  EXPECT_TRUE(fromNull < std::string_view("world"));
  EXPECT_TRUE(fromNull == std::string_view("hello"));

  fromNull.reserve(24);
  EXPECT_TRUE(fromNull.isHeapAllocated());
  fromNull.resize(0);
  EXPECT_TRUE(fromNull.empty());
  EXPECT_THAT(fromNull.c_str()[0], Eq('\0'));
  fromNull.clear();
  EXPECT_TRUE(fromNull.empty());
}

}  // namespace
}  // namespace donner
