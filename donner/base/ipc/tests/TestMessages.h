#pragma once
/// @file
///
/// Messages that the codec's unit tests and fuzzer share. They cover every kind of field.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>

#include "donner/base/ipc/MessageCodec.h"
#include "donner/base/ipc/MessageSchema.h"

namespace donner::ipc {

/// Enum with a last value, for range checks.
enum class TestMode : std::uint8_t { Fill, Stroke, Both };

/// Message that is stored inline in another one.
struct TestPoint {
  double x = 0;
  double y = 0;

  static constexpr auto Fields() {
    return std::tuple{Field{"x", &TestPoint::x}, Field{"y", &TestPoint::y}};
  }
};

/// Largest accepted size of \ref TestNode::name.
inline constexpr std::uint32_t kMaxTestNameBytes = 16;
/// Largest accepted size of \ref TestNode::children.
inline constexpr std::uint32_t kMaxTestChildren = 8;

/// Message that contains a list of itself, so the peer chooses the nesting depth.
struct TestNode {
  static constexpr std::uint32_t kMessageType = 2;

  std::uint32_t id = 0;
  std::string_view name;
  List<TestNode> children;

  static constexpr auto Fields() {
    return std::tuple{Field{"id", &TestNode::id}, Field{"name", &TestNode::name, kMaxTestNameBytes},
                      Field{"children", &TestNode::children, kMaxTestChildren}};
  }
};

/// Message with a field of each kind.
struct TestAllTypes {
  static constexpr std::uint32_t kMessageType = 1;

  bool flag = false;
  std::uint8_t u8 = 0;
  std::uint16_t u16 = 0;
  std::uint32_t u32 = 0;
  std::uint64_t u64 = 0;
  std::int8_t i8 = 0;
  std::int16_t i16 = 0;
  std::int32_t i32 = 0;
  std::int64_t i64 = 0;
  double real = 0;
  TestMode mode = TestMode::Fill;
  TestPoint point;
  std::string_view text;
  std::span<const std::uint8_t> bytes;
  List<TestNode> nodes;

  static constexpr auto Fields() {
    using Self = TestAllTypes;
    return std::tuple{Field{"flag", &Self::flag},
                      Field{"u8", &Self::u8},
                      Field{"u16", &Self::u16},
                      Field{"u32", &Self::u32},
                      Field{"u64", &Self::u64},
                      Field{"i8", &Self::i8},
                      Field{"i16", &Self::i16},
                      Field{"i32", &Self::i32},
                      Field{"i64", &Self::i64},
                      Field{"real", &Self::real},
                      Field{"mode", &Self::mode, TestMode::Both},
                      Field{"point", &Self::point},
                      Field{"text", &Self::text, 64},
                      Field{"bytes", &Self::bytes, 64},
                      Field{"nodes", &Self::nodes, kMaxTestChildren}};
  }
};

/// Message without fields.
struct TestEmpty {
  static constexpr std::uint32_t kMessageType = 3;

  static constexpr auto Fields() { return std::tuple{}; }
};

/// Every message that can be sent on its own.
using TestMessageSet = MessageSet<TestAllTypes, TestNode, TestEmpty>;

/// Protocol of the test messages.
inline constexpr Protocol kTestProtocol{
    .magic = 0x54504944,  // "DIPT"
    .version = 7,
    .limits = {.maxPayloadBytes = 1024, .maxDepth = 4, .maxElements = 20},
};

}  // namespace donner::ipc
