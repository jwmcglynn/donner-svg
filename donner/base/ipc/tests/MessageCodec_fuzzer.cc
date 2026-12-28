/// @file
///
/// Checks more than the absence of crashes. For every input that decodes:
///
/// - encoding the result gives back exactly the bytes of the frame,
/// - every string and byte span lies inside the input,
/// - the same frame without its last byte is incomplete, and
/// - lists stay inside the buffer when its bytes change after decoding.
///
/// Every input is also used to build a message that is within all limits. It must encode, and then
/// decode to the same values.

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <random>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/base/ipc/MessageCodec.h"
#include "donner/base/ipc/tests/TestMessages.h"

namespace donner::ipc {

namespace {

/// Stops the fuzzer in every build mode, unlike `assert`.
void Check(bool condition) {
  if (!condition) {
    __builtin_trap();
  }
}

/// Each limit can be exceeded without exceeding another one first: \ref TestNode takes at least 16
/// bytes, and a list of it holds at most \ref kMaxTestChildren.
constexpr Protocol kFuzzProtocol{
    .magic = kTestProtocol.magic,
    .version = kTestProtocol.version,
    .limits = {.maxPayloadBytes = 4096, .maxDepth = 16, .maxElements = 64},
};

void CheckInside(std::span<const std::uint8_t> input, const void* data, std::size_t size) {
  if (size == 0) {
    return;
  }
  const auto begin = reinterpret_cast<std::uintptr_t>(input.data());
  const auto position = reinterpret_cast<std::uintptr_t>(data);
  Check(position >= begin && position - begin <= input.size() &&
        size <= input.size() - (position - begin));
}

void CheckViews(std::span<const std::uint8_t> input, const TestEmpty& message) {
  UTILS_UNUSED(input);
  UTILS_UNUSED(message);
}

void CheckViews(std::span<const std::uint8_t> input, const TestNode& message) {
  CheckInside(input, message.name.data(), message.name.size());
  std::size_t visited = 0;
  Check(message.children
            .forEach([&](const TestNode& child) {
              ++visited;
              CheckViews(input, child);
            })
            .has_value());
  Check(visited == message.children.size());
}

void CheckViews(std::span<const std::uint8_t> input, const TestAllTypes& message) {
  CheckInside(input, message.text.data(), message.text.size());
  CheckInside(input, message.bytes.data(), message.bytes.size());
  Check(message.mode <= TestMode::Both);
  Check(message.nodes.forEach([&](const TestNode& node) { CheckViews(input, node); }).has_value());
}

/// Visits a list in a buffer that has changed since it was decoded. Reading it may fail.
void VisitChangedList(std::span<const std::uint8_t> buffer, const List<TestNode>& list,
                      std::uint32_t depthRemaining) {
  if (depthRemaining == 0) {
    return;
  }
  const Expected<void, IpcError> visited = list.forEach([&](const TestNode& node) {
    CheckInside(buffer, node.name.data(), node.name.size());
    VisitChangedList(buffer, node.children, depthRemaining - 1);
  });
  UTILS_UNUSED(visited);
}

/// Changes bytes of a frame after decoding it. \p frame must be valid.
void CheckChangedBuffer(std::span<const std::uint8_t> frame) {
  std::vector<std::uint8_t> buffer(frame.begin(), frame.end());
  const auto decoded = TestMessageSet::Decode(buffer, kFuzzProtocol);
  Check(decoded.has_value());

  List<TestNode> list;
  if (const auto* node = std::get_if<TestNode>(&decoded->message)) {
    list = node->children;
  } else if (const auto* allTypes = std::get_if<TestAllTypes>(&decoded->message)) {
    list = allTypes->nodes;
  }
  if (list.empty()) {
    return;
  }

  std::seed_seq seed(frame.begin(), frame.end());
  std::minstd_rand random(seed);
  constexpr int kChanges = 8;
  for (int i = 0; i < kChanges; ++i) {
    // Small values are more likely to give a size that is wrong but still fits.
    buffer[random() % buffer.size()] = static_cast<std::uint8_t>(random() % 64);
    VisitChangedList(buffer, list, kFuzzProtocol.limits.maxDepth);
  }
}

void CheckInput(std::span<const std::uint8_t> input) {
  const auto decoded = TestMessageSet::Decode(input, kFuzzProtocol);
  if (!decoded) {
    const IpcError& error = decoded.error();
    Check(error.offset <= input.size());
    Check(error.code != IpcErrorCode::IncompleteFrame || error.actual < error.expected);
    return;
  }

  Check(decoded->frameBytes >= kFrameHeaderBytes && decoded->frameBytes <= input.size());
  const std::span<const std::uint8_t> frame = input.first(decoded->frameBytes);
  std::visit([&](const auto& message) { CheckViews(frame, message); }, decoded->message);

  std::vector<std::uint8_t> encoded;
  Check(std::visit(
            [&](const auto& message) { return AppendMessage(message, kFuzzProtocol, encoded); },
            decoded->message)
            .has_value());
  Check(std::equal(encoded.begin(), encoded.end(), frame.begin(), frame.end()));

  const auto shortened = TestMessageSet::Decode(frame.first(frame.size() - 1), kFuzzProtocol);
  Check(!shortened && shortened.error().code == IpcErrorCode::IncompleteFrame);

  CheckChangedBuffer(frame);
}

/// Builds messages that are within all limits, with values from the input.
class MessageBuilder {
public:
  explicit MessageBuilder(std::span<const std::uint8_t> input) : input_(input) {}

  /// Returns a message that refers to the input and to this builder. \p depthRemaining is the
  /// number of nested levels that the message may have.
  template <details::Message T>
  T build(std::uint32_t depthRemaining) {
    T result{};
    std::apply(
        [&](const auto&... field) {
          (fill(field.limit, result.*(field.member), depthRemaining), ...);
        },
        T::Fields());
    return result;
  }

private:
  template <typename T>
  void fill(std::uint64_t limit, T& out, std::uint32_t depthRemaining) {
    if constexpr (details::ByteView<T>) {
      const std::span<const std::uint8_t> bytes = takeBytes(takeUint(1) % (limit + 1));
      if constexpr (std::is_same_v<T, std::string_view>) {
        out = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
      } else {
        out = bytes;
      }
    } else if constexpr (details::kIsList<T>) {
      // An element contains a list, which is one more level even if it is empty.
      std::uint64_t count = depthRemaining > 1 ? takeUint(1) % (limit + 1) : 0;
      count = std::min<std::uint64_t>(count, elementsRemaining_);
      elementsRemaining_ -= static_cast<std::uint32_t>(count);

      std::vector<TestNode> elements(static_cast<std::size_t>(count));
      for (TestNode& element : elements) {
        element = build<TestNode>(depthRemaining - 1);
      }
      out = List<TestNode>::FromItems(lists_.emplace_back(std::move(elements)));
    } else if constexpr (details::Message<T>) {
      out = build<T>(depthRemaining - 1);
    } else if constexpr (std::is_same_v<T, double>) {
      out = std::bit_cast<double>(takeUint(sizeof(T)));
    } else if constexpr (std::is_same_v<T, bool> || std::is_enum_v<T>) {
      out = static_cast<T>(takeUint(sizeof(T)) % (limit + 1));
    } else {
      out = static_cast<T>(takeUint(sizeof(T)));
    }
  }

  std::span<const std::uint8_t> takeBytes(std::uint64_t count) {
    const auto bytes =
        input_.first(static_cast<std::size_t>(std::min<std::uint64_t>(count, input_.size())));
    input_ = input_.subspan(bytes.size());
    return bytes;
  }

  std::uint64_t takeUint(std::size_t width) {
    std::uint64_t value = 0;
    for (const std::uint8_t byte : takeBytes(width)) {
      value = (value << 8) | byte;
    }
    return value;
  }

  std::span<const std::uint8_t> input_;
  std::uint32_t elementsRemaining_ = kFuzzProtocol.limits.maxElements;
  std::deque<std::vector<TestNode>> lists_;
};

template <details::Message T>
bool HasSameValues(const T& a, const T& b);

template <typename T>
bool IsSameValue(const T& a, const T& b) {
  if constexpr (std::is_same_v<T, double>) {
    return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
  } else if constexpr (details::ByteView<T>) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
  } else if constexpr (details::kIsList<T>) {
    std::vector<TestNode> elements;
    Check(a.forEach([&](const TestNode& node) { elements.push_back(node); }).has_value());
    std::size_t index = 0;
    bool same = a.size() == b.size();
    Check(b.forEach([&](const TestNode& node) {
             same = same && HasSameValues(elements[index++], node);
           }).has_value());
    return same;
  } else if constexpr (details::Message<T>) {
    return HasSameValues(a, b);
  } else {
    return a == b;
  }
}

template <details::Message T>
bool HasSameValues(const T& a, const T& b) {
  return std::apply(
      [&](const auto&... field) {
        return (IsSameValue(a.*(field.member), b.*(field.member)) && ...);
      },
      T::Fields());
}

template <details::Message T>
void CheckBuiltMessage(std::span<const std::uint8_t> input) {
  MessageBuilder builder(input);
  const T message = builder.build<T>(kFuzzProtocol.limits.maxDepth);

  std::vector<std::uint8_t> encoded;
  Check(AppendMessage(message, kFuzzProtocol, encoded).has_value());
  const auto decoded = TestMessageSet::Decode(encoded, kFuzzProtocol);
  Check(decoded.has_value() && std::holds_alternative<T>(decoded->message));
  Check(HasSameValues(message, std::get<T>(decoded->message)));
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::uint8_t> input(data, size);
  CheckInput(input);

  // Most mutations make the size in the header wrong. Correct it, so that they reach the payload.
  if (size >= kFrameHeaderBytes) {
    std::vector<std::uint8_t> resized(input.begin(), input.end());
    details::PatchUint32(resized, 0, kFuzzProtocol.magic);
    details::PatchUint32(resized, 4, kFuzzProtocol.version);
    details::PatchUint32(resized, 12, size - kFrameHeaderBytes);
    CheckInput(resized);
  }

  CheckBuiltMessage<TestAllTypes>(input);
  CheckBuiltMessage<TestNode>(input);
  return 0;
}

}  // namespace donner::ipc
