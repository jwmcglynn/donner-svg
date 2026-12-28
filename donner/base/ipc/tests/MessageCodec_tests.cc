#include "donner/base/ipc/MessageCodec.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include "donner/base/ipc/tests/TestMessages.h"

namespace donner::ipc {

using testing::AllOf;
using testing::ElementsAre;
using testing::ElementsAreArray;
using testing::Eq;
using testing::IsEmpty;
using testing::SizeIs;

namespace {

using Bytes = std::vector<std::uint8_t>;

/// Offset of the payload size in a frame header.
constexpr std::size_t kPayloadSizeOffset = 12;

/// Matches an \ref Expected that holds \p error.
MATCHER_P(FailsWith, error, "fails with " + testing::PrintToString(error)) {
  if (arg.has_value()) {
    *result_listener << "which succeeded";
    return false;
  }
  *result_listener << "which failed with " << arg.error();
  return arg.error() == error;
}

/// Matches an \ref Expected that holds an error with the given code and field.
MATCHER_P2(FailsWithCode, code, field,
           "fails with " + testing::PrintToString(code) + " in field '" + std::string(field) +
               "'") {
  if (arg.has_value()) {
    *result_listener << "which succeeded";
    return false;
  }
  *result_listener << "which failed with " << arg.error();
  return arg.error().code == code && arg.error().field == std::string_view(field);
}

/// Matches an \ref Expected that holds a value.
MATCHER(Succeeds, "succeeds") {
  if (!arg.has_value()) {
    *result_listener << "which failed with " << arg.error();
    return false;
  }
  return true;
}

/// Matches a string or byte span whose data lies inside \p buffer, which must be a span: a matcher
/// copies its argument, and a copied vector has another address.
MATCHER_P(RefersTo, buffer, "refers to the given buffer") {
  // As integers, since pointers into different arrays have no defined order or distance.
  const auto bufferBegin = reinterpret_cast<std::uintptr_t>(buffer.data());
  const auto begin = reinterpret_cast<std::uintptr_t>(arg.data());
  *result_listener << "which has " << arg.size() << " bytes at address " << begin
                   << ", and the buffer has " << buffer.size() << " bytes at " << bufferBegin;
  return begin >= bufferBegin && begin - bufferBegin <= buffer.size() &&
         arg.size() <= buffer.size() - (begin - bufferBegin);
}

/// Encodes \p message, or records a test failure and returns no bytes.
template <typename T>
Bytes Encode(const T& message, const Protocol& protocol = kTestProtocol) {
  Bytes out;
  EXPECT_THAT(AppendMessage(message, protocol, out), Succeeds());
  return out;
}

/// Decodes a message of type \a T, or records a test failure and returns an empty one.
template <typename T>
T DecodeAs(std::span<const std::uint8_t> bytes, const Protocol& protocol = kTestProtocol) {
  const auto decoded = TestMessageSet::Decode(bytes, protocol);
  EXPECT_THAT(decoded, Succeeds());
  if (!decoded || !std::holds_alternative<T>(decoded->message)) {
    ADD_FAILURE() << "Expected another message type";
    return T{};
  }
  return std::get<T>(decoded->message);
}

/// Encodes the decoded message again.
Bytes Reencode(const TestMessageSet::AnyMessage& message, const Protocol& protocol) {
  return std::visit([&](const auto& value) { return Encode(value, protocol); }, message);
}

/// Returns a frame with the header of the test protocol and the given payload.
Bytes MakeFrame(std::uint32_t messageType, const Bytes& payload) {
  Bytes frame;
  details::AppendFrameHeader(messageType, kTestProtocol, frame);
  details::PatchUint32(frame, kPayloadSizeOffset, payload.size());
  frame.insert(frame.end(), payload.begin(), payload.end());
  return frame;
}

/// Returns the encoding of a \ref TestNode whose name is empty and whose list has no elements, but
/// whose list header holds the given values.
Bytes MakeNodePayload(std::uint32_t childCount, std::uint32_t childBytes) {
  Bytes payload(16);  // id, size of name, count of children, size of children
  details::PatchUint32(payload, 8, childCount);
  details::PatchUint32(payload, 12, childBytes);
  return payload;
}

template <typename T>
std::vector<T> Collect(const List<T>& list) {
  std::vector<T> result;
  EXPECT_THAT(list.forEach([&](const T& element) { result.push_back(element); }), Succeeds());
  return result;
}

/// Returns a tree in which every node except the last one has one child. \p nodes stores them.
TestNode MakeChain(std::vector<TestNode>& nodes, std::size_t depth) {
  nodes.assign(depth, TestNode{});
  TestNode root;
  for (std::size_t i = depth; i > 0; --i) {
    nodes[i - 1] = root;
    root = TestNode{.children = List<TestNode>::FromItems(std::span(nodes).subspan(i - 1, 1))};
  }
  return root;
}

/// A message in which every field has a value that is not zero.
class MessageCodec : public testing::Test {
protected:
  const Bytes blob_{0xDE, 0xAD, 0xBE};
  const std::vector<TestNode> grandchildren_{{.id = 11, .name = "leaf"}};
  const std::vector<TestNode> nodes_{
      {.id = 1, .name = "a", .children = List<TestNode>::FromItems(grandchildren_)},
      {.id = 2, .name = ""}};
  const TestAllTypes message_{
      .flag = true,
      .u8 = 0xFE,
      .u16 = 0xFEDC,
      .u32 = 0xFEDCBA98,
      .u64 = 0xFEDCBA9876543210,
      .i8 = -2,
      .i16 = -300,
      .i32 = -70000,
      .i64 = std::numeric_limits<std::int64_t>::min(),
      .real = -1.5,
      .mode = TestMode::Both,
      .point = {.x = 0.25, .y = 1e300},
      .text = "hello",
      .bytes = blob_,
      .nodes = List<TestNode>::FromItems(nodes_),
  };
};

// The layout is a contract between two processes and with recorded files, so spell out the bytes.
TEST(MessageCodecLayout, GoldenBytes) {
  const std::vector<TestNode> children{{.id = 0x0A0B0C0D, .name = "b"}};
  const TestNode node{
      .id = 0x01020304, .name = "hi", .children = List<TestNode>::FromItems(children)};

  EXPECT_THAT(Encode(node), ElementsAreArray<int>({
                                'D',  'I',  'P',  'T',                   // Magic
                                7,    0,    0,    0,                     // Version
                                2,    0,    0,    0,                     // Message type
                                35,   0,    0,    0,                     // Payload size
                                0x04, 0x03, 0x02, 0x01,                  // id
                                2,    0,    0,    0,    'h', 'i',        // name
                                1,    0,    0,    0,                     // children: count
                                17,   0,    0,    0,                     // children: size in bytes
                                0x0D, 0x0C, 0x0B, 0x0A,                  // children[0].id
                                1,    0,    0,    0,    'b',             // children[0].name
                                0,    0,    0,    0,    0,   0,   0, 0,  // children[0].children
                            }));
}

TEST(MessageCodecLayout, MinimumSizes) {
  EXPECT_EQ(details::MinEncodedBytes<TestPoint>(), 16u);
  EXPECT_EQ(details::MinEncodedBytes<TestNode>(), 16u);
  EXPECT_EQ(details::MinEncodedBytes<TestEmpty>(), 0u);
}

struct MissingMember {
  std::uint32_t listed = 0;
  std::uint32_t forgotten = 0;

  static constexpr auto Fields() { return std::tuple{Field{"listed", &MissingMember::listed}}; }
};

struct RepeatedMember {
  std::uint32_t listed = 0;
  std::uint32_t forgotten = 0;

  static constexpr auto Fields() {
    return std::tuple{Field{"listed", &RepeatedMember::listed},
                      Field{"forgotten", &RepeatedMember::listed}};
  }
};

struct BaseWithTwoMembers {
  std::uint32_t listed = 0;
  std::uint32_t forgotten = 0;
};

struct MissingBaseMember : BaseWithTwoMembers {
  std::uint32_t own = 0;

  static constexpr auto Fields() {
    return std::tuple{Field{"own", &MissingBaseMember::own},
                      Field{"listed", &MissingBaseMember::listed}};
  }
};

// Naming the types converts the pointer, which hides that the member belongs to the base class.
struct MissingConvertedBaseMember : BaseWithTwoMembers {
  std::uint32_t own = 0;

  static constexpr auto Fields() {
    using Self = MissingConvertedBaseMember;
    return std::tuple{Field<Self, std::uint32_t>{"own", &Self::own},
                      Field<Self, std::uint32_t>{"listed", &Self::listed}};
  }
};

// The count of members ends early in the next three types, at a base class that is not an aggregate
// or at a reference.
struct NonAggregateBase {
  NonAggregateBase() {}
  std::uint32_t forgotten = 0;
};

struct MissingAllMembers : NonAggregateBase {
  std::uint32_t own = 0;

  static constexpr auto Fields() { return std::tuple{}; }
};

struct MissingMembersOfTwoBases : BaseWithTwoMembers, NonAggregateBase {
  std::uint32_t first = 0;
  std::uint32_t second = 0;

  static constexpr auto Fields() {
    return std::tuple{Field{"first", &MissingMembersOfTwoBases::first},
                      Field{"second", &MissingMembersOfTwoBases::second}};
  }
};

inline int gReferenced = 0;
struct MissingReference {
  std::uint32_t listed = 0;
  int& forgotten = gReferenced;

  static constexpr auto Fields() { return std::tuple{Field{"listed", &MissingReference::listed}}; }
};

static_assert(details::kListsEveryMember<TestAllTypes>);
static_assert(details::kListsEveryMember<TestEmpty>);
static_assert(!details::kListsEveryMember<MissingMember>);
static_assert(!details::kListsEveryMember<RepeatedMember>);
static_assert(!details::kListsEveryMember<MissingBaseMember>);
static_assert(!details::kListsEveryMember<MissingConvertedBaseMember>);
static_assert(!details::kListsEveryMember<MissingAllMembers>);
static_assert(!details::kListsEveryMember<MissingMembersOfTwoBases>);
static_assert(!details::kListsEveryMember<MissingReference>);

// A field of variable size needs a limit, and one of fixed size does not take one.
template <typename T, typename... Limit>
constexpr bool kCanDeclareField =
    std::is_constructible_v<Field<TestNode, T>, const char*, T TestNode::*, Limit...>;
static_assert(kCanDeclareField<std::string_view, std::uint32_t>);
static_assert(!kCanDeclareField<std::string_view>);
static_assert(!kCanDeclareField<std::span<const std::uint8_t>>);
static_assert(!kCanDeclareField<List<TestNode>>);
static_assert(kCanDeclareField<TestMode, TestMode>);
static_assert(!kCanDeclareField<TestMode>);
static_assert(kCanDeclareField<std::uint32_t>);
static_assert(!kCanDeclareField<std::uint32_t, std::uint32_t>);
// Types that own memory are not allowed, and neither are pointers or other built-in types.
static_assert(!kCanDeclareField<std::string, std::uint32_t>);
static_assert(!kCanDeclareField<wchar_t>);
static_assert(!kCanDeclareField<const char*>);

TEST_F(MessageCodec, RoundTripsEveryFieldType) {
  const Bytes encoded = Encode(message_);
  const TestAllTypes decoded = DecodeAs<TestAllTypes>(encoded);

  EXPECT_THAT(decoded, AllOf(testing::Field("flag", &TestAllTypes::flag, true),
                             testing::Field("u8", &TestAllTypes::u8, 0xFE),
                             testing::Field("u16", &TestAllTypes::u16, 0xFEDC),
                             testing::Field("u32", &TestAllTypes::u32, 0xFEDCBA98),
                             testing::Field("u64", &TestAllTypes::u64, 0xFEDCBA9876543210),
                             testing::Field("i8", &TestAllTypes::i8, -2),
                             testing::Field("i16", &TestAllTypes::i16, -300),
                             testing::Field("i32", &TestAllTypes::i32, -70000),
                             testing::Field("i64", &TestAllTypes::i64,
                                            std::numeric_limits<std::int64_t>::min()),
                             testing::Field("real", &TestAllTypes::real, -1.5),
                             testing::Field("mode", &TestAllTypes::mode, TestMode::Both)));
  EXPECT_THAT(decoded.point, AllOf(testing::Field("x", &TestPoint::x, 0.25),
                                   testing::Field("y", &TestPoint::y, 1e300)));
  EXPECT_THAT(decoded.text, Eq("hello"));
  EXPECT_THAT(decoded.bytes, ElementsAre(0xDE, 0xAD, 0xBE));

  const std::vector<TestNode> nodes = Collect(decoded.nodes);
  ASSERT_THAT(nodes, ElementsAre(AllOf(testing::Field("id", &TestNode::id, 1u),
                                       testing::Field("name", &TestNode::name, "a")),
                                 AllOf(testing::Field("id", &TestNode::id, 2u),
                                       testing::Field("name", &TestNode::name, ""))));
  EXPECT_THAT(Collect(nodes[0].children),
              ElementsAre(AllOf(testing::Field("id", &TestNode::id, 11u),
                                testing::Field("name", &TestNode::name, "leaf"))));
  EXPECT_THAT(Collect(nodes[1].children), IsEmpty());
}

TEST_F(MessageCodec, ReencodingGivesTheSameBytes) {
  const Bytes encoded = Encode(message_);
  const auto decoded = TestMessageSet::Decode(encoded, kTestProtocol);
  ASSERT_THAT(decoded, Succeeds());
  EXPECT_THAT(Reencode(decoded->message, kTestProtocol), ElementsAreArray(encoded));
}

TEST_F(MessageCodec, PreservesNanBits) {
  const double nan = std::bit_cast<double>(std::uint64_t{0x7FF8'0000'DEAD'BEEF});
  const Bytes encoded = Encode(TestAllTypes{.real = nan});
  EXPECT_EQ(std::bit_cast<std::uint64_t>(DecodeAs<TestAllTypes>(encoded).real),
            0x7FF8'0000'DEAD'BEEF);
}

TEST_F(MessageCodec, RoundTripsMessageWithoutFields) {
  const Bytes encoded = Encode(TestEmpty{});
  EXPECT_THAT(encoded, SizeIs(kFrameHeaderBytes));
  DecodeAs<TestEmpty>(encoded);
}

TEST_F(MessageCodec, DecodedViewsReferToTheInput) {
  Bytes buffer = Encode(message_);
  const TestAllTypes decoded = DecodeAs<TestAllTypes>(buffer);
  const std::vector<TestNode> nodes = Collect(decoded.nodes);

  EXPECT_THAT(decoded.text, RefersTo(std::span(buffer)));
  EXPECT_THAT(decoded.bytes, RefersTo(std::span(buffer)));
  ASSERT_THAT(nodes, SizeIs(2));
  EXPECT_THAT(nodes[0].name, RefersTo(std::span(buffer)));

  // A copy would not see this change.
  const std::string_view text = "hello";
  *std::search(buffer.begin(), buffer.end(), text.begin(), text.end()) = 'j';
  EXPECT_THAT(decoded.text, Eq("jello"));
}

TEST_F(MessageCodec, DecodesAtEveryAlignment) {
  const Bytes encoded = Encode(message_);
  for (std::size_t offset = 0; offset < alignof(std::uint64_t); ++offset) {
    SCOPED_TRACE(testing::Message() << "offset " << offset);
    Bytes shifted(offset, 0xFF);
    shifted.insert(shifted.end(), encoded.begin(), encoded.end());

    const auto decoded = TestMessageSet::Decode(std::span(shifted).subspan(offset), kTestProtocol);
    ASSERT_THAT(decoded, Succeeds());
    EXPECT_THAT(Reencode(decoded->message, kTestProtocol), ElementsAreArray(encoded));
  }
}

TEST_F(MessageCodec, EveryPrefixIsIncomplete) {
  const Bytes encoded = Encode(message_);
  for (std::size_t size = 0; size < encoded.size(); ++size) {
    const std::size_t needed = size < kFrameHeaderBytes ? kFrameHeaderBytes : encoded.size();
    EXPECT_THAT(TestMessageSet::Decode(std::span(encoded).first(size), kTestProtocol),
                FailsWith(IpcError{.code = IpcErrorCode::IncompleteFrame,
                                   .offset = size,
                                   .actual = size,
                                   .expected = needed}));
  }
}

// Here the header agrees with the shorter payload, as a hostile peer can arrange.
TEST_F(MessageCodec, EveryShorterPayloadIsTruncated) {
  const Bytes encoded = Encode(message_);
  for (std::size_t size = kFrameHeaderBytes; size < encoded.size(); ++size) {
    SCOPED_TRACE(testing::Message() << "frame size " << size);
    Bytes shortened(encoded.begin(), encoded.begin() + static_cast<std::ptrdiff_t>(size));
    details::PatchUint32(shortened, kPayloadSizeOffset, size - kFrameHeaderBytes);

    const auto decoded = TestMessageSet::Decode(shortened, kTestProtocol);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, IpcErrorCode::TruncatedField) << decoded.error();
    EXPECT_LE(decoded.error().offset, size);
  }
}

TEST_F(MessageCodec, ReadsConsecutiveFrames) {
  Bytes stream;
  ASSERT_THAT(AppendMessage(TestNode{.id = 1}, kTestProtocol, stream), Succeeds());
  const std::size_t secondFrame = stream.size();
  ASSERT_THAT(AppendMessage(TestNode{.id = 2}, kTestProtocol, stream), Succeeds());

  const auto first = TestMessageSet::Decode(stream, kTestProtocol);
  ASSERT_THAT(first, Succeeds());
  EXPECT_EQ(first->frameBytes, secondFrame);
  EXPECT_EQ(DecodeAs<TestNode>(std::span(stream).subspan(first->frameBytes)).id, 2u);
}

TEST_F(MessageCodec, RejectsBadMagic) {
  Bytes frame = Encode(TestEmpty{});
  frame[0] = 'X';
  EXPECT_THAT(TestMessageSet::Decode(frame, kTestProtocol),
              FailsWith(IpcError{
                  .code = IpcErrorCode::BadMagic, .actual = 0x54504958, .expected = 0x54504944}));
}

TEST_F(MessageCodec, RejectsOtherVersions) {
  for (const std::uint32_t version : {6u, 8u}) {
    Protocol other = kTestProtocol;
    other.version = version;
    EXPECT_THAT(TestMessageSet::Decode(Encode(TestEmpty{}, other), kTestProtocol),
                FailsWith(IpcError{.code = IpcErrorCode::UnsupportedVersion,
                                   .offset = 4,
                                   .actual = version,
                                   .expected = 7}));
  }
}

TEST_F(MessageCodec, RejectsUnknownMessageType) {
  const IpcError error{.code = IpcErrorCode::UnknownMessageType, .offset = 8, .actual = 99};
  EXPECT_THAT(TestMessageSet::Decode(MakeFrame(99, {}), kTestProtocol), FailsWith(error));
  EXPECT_THAT(TestMessageSet::DecodeHeader(MakeFrame(99, {}), kTestProtocol), FailsWith(error));
}

// Each direction has its own set, so a peer cannot send a message that only its receiver may send.
TEST_F(MessageCodec, RejectsMessageOfAnotherSet) {
  EXPECT_THAT(MessageSet<TestEmpty>::Decode(Encode(TestNode{}), kTestProtocol),
              FailsWithCode(IpcErrorCode::UnknownMessageType, ""));
}

TEST_F(MessageCodec, HeaderAloneRejectsLargePayload) {
  Bytes header = Encode(TestEmpty{});
  details::PatchUint32(header, kPayloadSizeOffset, 1024);
  const auto accepted = TestMessageSet::DecodeHeader(header, kTestProtocol);
  ASSERT_THAT(accepted, Succeeds());
  EXPECT_EQ(accepted->payloadBytes, 1024u);

  details::PatchUint32(header, kPayloadSizeOffset, 1025);
  EXPECT_THAT(
      TestMessageSet::DecodeHeader(header, kTestProtocol),
      FailsWith(IpcError{
          .code = IpcErrorCode::LimitExceeded, .offset = 12, .actual = 1025, .expected = 1024}));
}

TEST_F(MessageCodec, RejectsBytesAfterTheLastField) {
  EXPECT_THAT(TestMessageSet::Decode(MakeFrame(TestEmpty::kMessageType, {0}), kTestProtocol),
              FailsWith(IpcError{.code = IpcErrorCode::TrailingBytes, .offset = 16, .actual = 1}));
}

TEST_F(MessageCodec, RejectsBytesAfterTheLastListElement) {
  Bytes payload = MakeNodePayload(/*childCount=*/0, /*childBytes=*/2);
  payload.resize(payload.size() + 2);
  EXPECT_THAT(
      TestMessageSet::Decode(MakeFrame(TestNode::kMessageType, payload), kTestProtocol),
      FailsWith(IpcError{
          .code = IpcErrorCode::TrailingBytes, .field = "children", .offset = 32, .actual = 2}));
}

TEST_F(MessageCodec, RejectsListCountThatCannotFit) {
  const Bytes payload = MakeNodePayload(/*childCount=*/8, /*childBytes=*/0);
  EXPECT_THAT(TestMessageSet::Decode(MakeFrame(TestNode::kMessageType, payload), kTestProtocol),
              FailsWith(IpcError{.code = IpcErrorCode::TruncatedField,
                                 .field = "children",
                                 .offset = 24,
                                 .actual = 0,
                                 .expected = 8}));
}

TEST_F(MessageCodec, RejectsInvalidBoolAndEnum) {
  Bytes frame = Encode(message_);
  frame[kFrameHeaderBytes] = 2;
  EXPECT_THAT(TestMessageSet::Decode(frame, kTestProtocol),
              FailsWith(IpcError{.code = IpcErrorCode::InvalidValue,
                                 .field = "flag",
                                 .offset = kFrameHeaderBytes,
                                 .actual = 2,
                                 .expected = 1}));

  // The fields before `mode` have a fixed size.
  constexpr std::size_t kModeOffset = kFrameHeaderBytes + 1 + 1 + 2 + 4 + 8 + 1 + 2 + 4 + 8 + 8;
  frame = Encode(message_);
  frame[kModeOffset] = 3;
  EXPECT_THAT(TestMessageSet::Decode(frame, kTestProtocol),
              FailsWith(IpcError{.code = IpcErrorCode::InvalidValue,
                                 .field = "mode",
                                 .offset = kModeOffset,
                                 .actual = 3,
                                 .expected = 2}));
}

TEST_F(MessageCodec, StringLimit) {
  const std::string longest(kMaxTestNameBytes, 'x');
  EXPECT_THAT(DecodeAs<TestNode>(Encode(TestNode{.name = longest})).name, Eq(longest));

  const std::string tooLong(kMaxTestNameBytes + 1, 'x');
  Bytes out{1, 2, 3};
  EXPECT_THAT(AppendMessage(TestNode{.name = tooLong}, kTestProtocol, out),
              FailsWith(IpcError{.code = IpcErrorCode::LimitExceeded,
                                 .field = "name",
                                 .offset = kFrameHeaderBytes + 4,
                                 .actual = 17,
                                 .expected = 16}));
  EXPECT_THAT(out, ElementsAre(1, 2, 3)) << "A failed call must not change the output";

  // The decoder checks the limit itself, before it looks for the bytes.
  EXPECT_THAT(TestMessageSet::Decode(MakeFrame(TestNode::kMessageType, {0, 0, 0, 0, 17, 0, 0, 0}),
                                     kTestProtocol),
              FailsWith(IpcError{.code = IpcErrorCode::LimitExceeded,
                                 .field = "name",
                                 .offset = kFrameHeaderBytes + 4,
                                 .actual = 17,
                                 .expected = 16}));
}

TEST_F(MessageCodec, ListCountLimit) {
  std::vector<TestNode> children(kMaxTestChildren);
  const Bytes encoded = Encode(TestNode{.children = List<TestNode>::FromItems(children)});
  EXPECT_THAT(DecodeAs<TestNode>(encoded).children, SizeIs(kMaxTestChildren));

  children.emplace_back();
  Bytes out;
  EXPECT_THAT(
      AppendMessage(TestNode{.children = List<TestNode>::FromItems(children)}, kTestProtocol, out),
      FailsWithCode(IpcErrorCode::LimitExceeded, "children"));

  // The largest possible count and size, to check that neither overflows.
  const Bytes payload = MakeNodePayload(/*childCount=*/0xFFFFFFFF, /*childBytes=*/0xFFFFFFFF);
  EXPECT_THAT(TestMessageSet::Decode(MakeFrame(TestNode::kMessageType, payload), kTestProtocol),
              FailsWith(IpcError{.code = IpcErrorCode::LimitExceeded,
                                 .field = "children",
                                 .offset = 24,
                                 .actual = 0xFFFFFFFF,
                                 .expected = kMaxTestChildren}));
}

/// Encodes with \p sender and checks that \p receiver, which has a lower limit, rejects the
/// message, and that encoding with \p receiver fails in the same field.
void ExpectOverLimit(const TestNode& node, const Protocol& sender, const Protocol& receiver,
                     std::string_view field, std::uint64_t actual, std::uint64_t limit) {
  const auto isOverLimit =
      AllOf(testing::Field("code", &IpcError::code, IpcErrorCode::LimitExceeded),
            testing::Field("field", &IpcError::field, field),
            testing::Field("actual", &IpcError::actual, actual),
            testing::Field("expected", &IpcError::expected, limit));

  const Bytes encoded = Encode(node, sender);
  const auto decoded = TestMessageSet::Decode(encoded, receiver);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_THAT(decoded.error(), isOverLimit);

  Bytes out;
  const auto appended = AppendMessage(node, receiver, out);
  ASSERT_FALSE(appended.has_value());
  EXPECT_THAT(appended.error(), isOverLimit);
  EXPECT_THAT(out, IsEmpty());
}

TEST_F(MessageCodec, DepthLimit) {
  std::vector<TestNode> storage;
  const TestNode deepest = MakeChain(storage, 3);
  // The empty list of the last node is one more level.
  EXPECT_THAT(Reencode(DecodeAs<TestNode>(Encode(deepest)), kTestProtocol),
              ElementsAreArray(Encode(deepest)));

  Protocol sender = kTestProtocol;
  sender.limits.maxDepth = 5;
  std::vector<TestNode> deeperStorage;
  ExpectOverLimit(MakeChain(deeperStorage, 4), sender, kTestProtocol, "children", 5, 4);
}

TEST_F(MessageCodec, TotalElementLimit) {
  // 4 + 4 * 4 elements, so no single list is near its own limit.
  const std::vector<TestNode> inner(4);
  std::vector<TestNode> outer(4, TestNode{.children = List<TestNode>::FromItems(inner)});
  const Bytes encoded = Encode(TestNode{.children = List<TestNode>::FromItems(outer)});
  EXPECT_THAT(DecodeAs<TestNode>(encoded).children, SizeIs(4));

  outer.emplace_back();
  Protocol sender = kTestProtocol;
  sender.limits.maxElements = 21;
  ExpectOverLimit(TestNode{.children = List<TestNode>::FromItems(outer)}, sender, kTestProtocol,
                  "children", 21, 20);
}

TEST_F(MessageCodec, PayloadLimit) {
  Protocol exact = kTestProtocol;
  exact.limits.maxPayloadBytes = 20;
  const TestNode fits{.name = "1234"};
  EXPECT_THAT(DecodeAs<TestNode>(Encode(fits, exact), exact).name, Eq("1234"));

  Bytes out;
  EXPECT_THAT(AppendMessage(TestNode{.name = "12345"}, exact, out),
              FailsWith(IpcError{.code = IpcErrorCode::LimitExceeded,
                                 .field = "children",
                                 .offset = kFrameHeaderBytes + 13,
                                 .actual = 21,
                                 .expected = 20}));
}

TEST_F(MessageCodec, DefaultLimitsRejectEveryPayload) {
  const Protocol unlimitedByMistake{.magic = 1, .version = 1};
  Bytes out;
  EXPECT_THAT(AppendMessage(TestEmpty{}, unlimitedByMistake, out), Succeeds());
  EXPECT_THAT(AppendMessage(TestNode{}, unlimitedByMistake, out),
              FailsWithCode(IpcErrorCode::LimitExceeded, "id"));
}

// The caller broke the contract by letting the buffer change. Reads must still stay inside it.
TEST_F(MessageCodec, ListDetectsBufferChangeAfterDecoding) {
  const std::vector<TestNode> children{{.id = 1, .name = "a"}};
  Bytes buffer = Encode(TestNode{.children = List<TestNode>::FromItems(children)});
  const TestNode decoded = DecodeAs<TestNode>(buffer);

  // Size of the child's name: after the header, id, name, list header and the child's id.
  constexpr std::size_t kChildNameSizeOffset = kFrameHeaderBytes + 4 + 4 + 8 + 4;
  details::PatchUint32(buffer, kChildNameSizeOffset, 16);
  EXPECT_THAT(decoded.children.forEach([](const TestNode&) { FAIL() << "Must not be called"; }),
              FailsWith(IpcError{.code = IpcErrorCode::TruncatedField,
                                 .field = "name",
                                 .offset = 8,
                                 .actual = 9,
                                 .expected = 16}));
}

TEST(IpcError, PrintsEveryPartOfTheError) {
  EXPECT_THAT(testing::PrintToString(IpcError{.code = IpcErrorCode::LimitExceeded,
                                              .field = "source",
                                              .offset = 24,
                                              .actual = 65,
                                              .expected = 64}),
              Eq("LimitExceeded in field 'source' at byte 24: got 65, expected 64"));
  EXPECT_THAT(testing::PrintToString(
                  IpcError{.code = IpcErrorCode::TrailingBytes, .offset = 16, .actual = 1}),
              Eq("TrailingBytes at byte 16: got 1, expected 0"));
}

}  // namespace

}  // namespace donner::ipc
