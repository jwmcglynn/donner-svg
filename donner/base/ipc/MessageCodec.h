#pragma once
/// @file
///
/// Encodes and decodes framed messages that cross a trust boundary.
///
/// A frame is a 16-byte header followed by a payload:
///
/// | Offset | Type  | Meaning                                    |
/// | ------ | ----- | ------------------------------------------ |
/// | 0      | `u32` | Magic number of the protocol               |
/// | 4      | `u32` | Version of the protocol                    |
/// | 8      | `u32` | Message type                               |
/// | 12     | `u32` | Payload size in bytes, without this header |
///
/// The payload holds the fields in the order of `Fields()`, without padding, names or tags:
///
/// - Integers, enums and `double` are little-endian. `bool` is one byte, 0 or 1.
/// - A string or byte span is a `u32` size and its bytes.
/// - A list is a `u32` element count, a `u32` size in bytes, and its elements.
/// - A nested message is its fields.
///
/// Each value has one encoding, and every byte of a payload belongs to one field, so encoding a
/// decoded message gives back the same bytes.
///
/// Decoding checks sizes, counts, depth and the range of `bool` and enum fields. It does not check
/// what the values mean: a `double` can be NaN, a string can be invalid UTF-8, and an index can be
/// out of range for the data that it refers to. The receiver must check that itself.

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/base/Utils.h"
#include "donner/base/ipc/IpcError.h"
#include "donner/base/ipc/MessageSchema.h"

namespace donner::ipc {

/// Size of a frame header in bytes.
inline constexpr std::size_t kFrameHeaderBytes = 16;

/// Limits for a whole message, on top of the limit of each field. The default accepts only messages
/// without a payload.
struct MessageLimits {
  std::uint32_t maxPayloadBytes = 0;  //!< Largest payload.
  /// Deepest nesting of lists and inline messages. Decoding recurses once per level, so this also
  /// bounds stack use.
  std::uint32_t maxDepth = 0;
  std::uint32_t maxElements = 0;  //!< Most list elements in one message, over all of its lists.
};

/// Identifies a protocol. Both peers must use the same values.
struct Protocol {
  std::uint32_t magic = 0;    //!< Distinguishes the protocol from other data.
  std::uint32_t version = 0;  //!< Changes whenever the encoding or meaning of a message changes.
  MessageLimits limits;       //!< Limits for each message.
};

/// Header of a frame, after its magic number and version were checked.
struct FrameHeader {
  std::uint32_t messageType = 0;   //!< Type of the message.
  std::uint32_t payloadBytes = 0;  //!< Size of the payload, within the limit of the protocol.
};

namespace details {

/// Checks the magic number, the version and the payload size.
Expected<FrameHeader, IpcError> DecodeFrameHeader(std::span<const std::uint8_t> bytes,
                                                  const Protocol& protocol);

/// Appends a header with a payload size of zero.
void AppendFrameHeader(std::uint32_t messageType, const Protocol& protocol,
                       std::vector<std::uint8_t>& out);

/// Overwrites the four bytes at \p offset. The value must fit in 32 bits.
void PatchUint32(std::vector<std::uint8_t>& out, std::size_t offset, std::size_t value);

/// Reads fields in order. After a function returns false, \ref error is set and the decoder must
/// not be used again.
class Decoder {
public:
  enum class ListMode : std::uint8_t {
    Validate,  ///< Decode every element, to check it.
    Skip,      ///< Check only the header of a list. For elements of a list that was validated.
  };

  Decoder(std::span<const std::uint8_t> bytes UTILS_LIFETIME_BOUND, const MessageLimits& limits,
          std::size_t baseOffset, ListMode listMode)
      : bytes_(bytes),
        end_(bytes.size()),
        baseOffset_(baseOffset),
        limits_(limits),
        listMode_(listMode) {}

  /// Reads all fields of \p out.
  template <Message T>
  [[nodiscard]] bool decode(T& out) {
    static_assert(kListsEveryMember<T>, "Fields() must list each member of the message once");
    static constexpr auto kFields = T::Fields();
    return std::apply(
        [&](const auto&... field) { return (decodeField(field, out.*(field.member)) && ...); },
        kFields);
  }

  /// Checks that all bytes were read. \p field is the list that ends here, or empty for a message.
  [[nodiscard]] bool finish(std::string_view field);

  const IpcError& error() const UTILS_LIFETIME_BOUND { return error_; }

private:
  struct ListHeader {
    std::span<const std::uint8_t> encoded;
    std::uint32_t count = 0;
  };

  template <typename Owner, typename T>
  bool decodeField(const Field<Owner, T>& field, T& out) {
    if constexpr (std::is_same_v<T, std::string_view>) {
      std::span<const std::uint8_t> bytes;
      if (!readBytes(field.name, field.limit, bytes)) {
        return false;
      }
      out = std::string_view(reinterpret_cast<const char*>(bytes.data()),  // NOLINT: Byte view
                             bytes.size());
      return true;
    } else if constexpr (ByteView<T>) {
      return readBytes(field.name, field.limit, out);
    } else if constexpr (kIsList<T>) {
      return decodeList(field.name, field.limit, out);
    } else if constexpr (Message<T>) {
      if (!enter(field.name) || !decode(out)) {
        return false;
      }
      leave();
      return true;
    } else {
      std::uint64_t value = 0;
      if (!readUint(field.name, sizeof(T), field.limit, value)) {
        return false;
      }
      if constexpr (std::is_same_v<T, double>) {
        out = std::bit_cast<double>(value);
      } else {
        out = static_cast<T>(value);
      }
      return true;
    }
  }

  template <typename T>
  bool decodeList(std::string_view field, std::uint64_t maxCount, List<T>& out) {
    static_assert(Message<T>, "A list element must be a message");
    static_assert(MinEncodedBytes<T>() > 0, "A list element must have at least one field");

    ListHeader header;
    if (!readListHeader(field, maxCount, MinEncodedBytes<T>(), header)) {
      return false;
    }

    if (listMode_ == ListMode::Skip) {
      position_ += header.encoded.size();
    } else {
      if (!enter(field)) {
        return false;
      }
      const std::size_t outerEnd = std::exchange(end_, position_ + header.encoded.size());
      for (std::uint32_t i = 0; i < header.count; ++i) {
        T element{};
        if (!decode(element)) {
          return false;
        }
      }
      if (!finish(field)) {
        return false;
      }
      end_ = outerEnd;
      leave();
    }

    out = List<T>(header.encoded, header.count);
    return true;
  }

  std::size_t remaining() const { return end_ - position_; }
  bool readUint(std::string_view field, std::size_t width, std::uint64_t maxValue,
                std::uint64_t& out);
  bool readBytes(std::string_view field, std::uint64_t maxCount,
                 std::span<const std::uint8_t>& out);
  bool readListHeader(std::string_view field, std::uint64_t maxCount, std::uint64_t minElementBytes,
                      ListHeader& out);
  bool enter(std::string_view field);
  void leave() { --depth_; }
  bool fail(IpcErrorCode code, std::string_view field, std::size_t position, std::uint64_t actual,
            std::uint64_t expected);

  std::span<const std::uint8_t> bytes_;
  std::size_t position_ = 0;
  std::size_t end_;  //!< End of the message or list that is being read, at most `bytes_.size()`.
  std::size_t baseOffset_;
  MessageLimits limits_;
  std::uint32_t depth_ = 0;     //!< At most `limits_.maxDepth`.
  std::uint32_t elements_ = 0;  //!< At most `limits_.maxElements`.
  ListMode listMode_;
  IpcError error_;
};

/// Appends fields to a payload that starts at the end of the output. After a function returns
/// false, \ref error is set and the output holds a partial payload.
class Encoder {
public:
  Encoder(std::vector<std::uint8_t>& out UTILS_LIFETIME_BOUND, const MessageLimits& limits)
      : out_(out), payloadStart_(out.size()), limits_(limits) {}

  /// Appends all fields of \p in.
  template <Message T>
  [[nodiscard]] bool encode(const T& in) {
    static_assert(kListsEveryMember<T>, "Fields() must list each member of the message once");
    static constexpr auto kFields = T::Fields();
    return std::apply(
        [&](const auto&... field) { return (encodeField(field, in.*(field.member)) && ...); },
        kFields);
  }

  /// Size of the payload so far.
  std::size_t payloadBytes() const { return out_.size() - payloadStart_; }

  const IpcError& error() const UTILS_LIFETIME_BOUND { return error_; }

private:
  template <typename Owner, typename T>
  bool encodeField(const Field<Owner, T>& field, const T& in) {
    if constexpr (std::is_same_v<T, std::string_view>) {
      return writeBytes(field.name, field.limit,
                        {reinterpret_cast<const std::uint8_t*>(in.data()),  // NOLINT: Byte view
                         in.size()});
    } else if constexpr (ByteView<T>) {
      return writeBytes(field.name, field.limit, in);
    } else if constexpr (kIsList<T>) {
      return encodeList(field.name, field.limit, in);
    } else if constexpr (Message<T>) {
      if (!enter(field.name) || !encode(in)) {
        return false;
      }
      leave();
      return true;
    } else if constexpr (std::is_same_v<T, double>) {
      return writeUint(field.name, sizeof(T), field.limit, std::bit_cast<std::uint64_t>(in));
    } else if constexpr (std::is_same_v<T, bool>) {
      return writeUint(field.name, sizeof(T), field.limit, in ? 1 : 0);
    } else {
      return writeUint(field.name, sizeof(T), field.limit,
                       static_cast<std::uint64_t>(static_cast<std::make_unsigned_t<T>>(in)));
    }
  }

  template <typename T>
  bool encodeList(std::string_view field, std::uint64_t maxCount, const List<T>& in) {
    std::size_t elementsStart = 0;
    if (!beginList(field, maxCount, in.size(), elementsStart) || !enter(field)) {
      return false;
    }

    bool encoded = true;
    const Expected<void, IpcError> visited =
        in.forEach([&](const T& element) { encoded = encoded && encode(element); });
    if (!encoded) {
      return false;
    }
    if (!visited) {
      error_ = visited.error();
      return false;
    }

    endList(elementsStart);
    leave();
    return true;
  }

  bool reserve(std::string_view field, std::uint64_t count);
  bool writeUint(std::string_view field, std::size_t width, std::uint64_t maxValue,
                 std::uint64_t value);
  bool writeBytes(std::string_view field, std::uint64_t maxCount,
                  std::span<const std::uint8_t> bytes);
  /// Appends a list header. Its size in bytes stays zero until \ref endList sets it.
  bool beginList(std::string_view field, std::uint64_t maxCount, std::size_t count,
                 std::size_t& elementsStart);
  void endList(std::size_t elementsStart);
  bool enter(std::string_view field);
  void leave() { --depth_; }
  bool fail(IpcErrorCode code, std::string_view field, std::uint64_t actual,
            std::uint64_t expected);

  std::vector<std::uint8_t>& out_;
  std::size_t payloadStart_;
  MessageLimits limits_;
  std::uint32_t depth_ = 0;     //!< At most `limits_.maxDepth`.
  std::uint32_t elements_ = 0;  //!< At most `limits_.maxElements`.
  IpcError error_;
};

/// A message that can be sent on its own.
template <typename T>
concept TopLevelMessage = Message<T> && requires {
  { T::kMessageType } -> std::convertible_to<std::uint32_t>;
};

/// Returns true if no two of \p types are equal.
template <std::size_t Count>
consteval bool AreUnique(const std::uint32_t (&types)[Count]) {
  for (std::size_t i = 0; i < Count; ++i) {
    for (std::size_t j = i + 1; j < Count; ++j) {
      if (types[i] == types[j]) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace details

/**
 * Appends \p message to \p out as one frame.
 *
 * It applies the same limits as decoding, so a peer with the same protocol accepts the frame.
 * On an error, \p out is unchanged.
 *
 * @param message Message to encode. Its strings, spans and lists must not refer to \p out.
 * @param protocol Protocol of the peer.
 * @param out Buffer to append to.
 */
template <details::TopLevelMessage T>
[[nodiscard]] Expected<void, IpcError> AppendMessage(const T& message, const Protocol& protocol,
                                                     std::vector<std::uint8_t>& out) {
  const std::size_t frameStart = out.size();
  details::AppendFrameHeader(T::kMessageType, protocol, out);

  details::Encoder encoder(out, protocol.limits);
  if (!encoder.encode(message)) {
    out.resize(frameStart);
    return Unexpected(encoder.error());
  }

  details::PatchUint32(out, frameStart + kFrameHeaderBytes - sizeof(std::uint32_t),
                       encoder.payloadBytes());
  return {};
}

/**
 * The messages that one side of a protocol accepts.
 *
 * Give each direction its own set. A peer that sends a message meant for the other direction is
 * then rejected with \ref IpcErrorCode::UnknownMessageType.
 *
 * @tparam Messages Message types, each with a different `kMessageType`.
 */
template <details::TopLevelMessage... Messages>
class MessageSet {
  static_assert(sizeof...(Messages) > 0);
  static_assert(details::AreUnique({std::uint32_t{Messages::kMessageType}...}),
                "Each message must have a different kMessageType");

public:
  /// Holds one of the accepted messages.
  using AnyMessage = std::variant<Messages...>;

  /// Result of decoding one frame.
  struct Decoded {
    /// The message. Its strings, spans and lists refer to the decoded buffer.
    AnyMessage message;
    /// Size of the frame, which is where the next frame of a stream starts.
    std::size_t frameBytes = 0;
  };

  /**
   * Checks the header of the frame at the start of \p bytes, and that its type is in this set. Use
   * it to find out how large a buffer the frame needs, before storing any of its payload.
   *
   * @param bytes Buffer with at least \ref kFrameHeaderBytes bytes.
   * @param protocol Protocol of the receiver.
   */
  [[nodiscard]] static Expected<FrameHeader, IpcError> DecodeHeader(
      std::span<const std::uint8_t> bytes, const Protocol& protocol) {
    Expected<FrameHeader, IpcError> header = details::DecodeFrameHeader(bytes, protocol);
    if (header && !((header->messageType == Messages::kMessageType) || ...)) {
      return Unexpected(IpcError{.code = IpcErrorCode::UnknownMessageType,
                                 .offset = 2 * sizeof(std::uint32_t),
                                 .actual = header->messageType});
    }
    return header;
  }

  /**
   * Decodes the frame at the start of \p bytes. Bytes after the frame are ignored.
   *
   * The message refers to \p bytes and nothing is copied, so \p bytes must stay valid and must not
   * change while the message is in use. In particular, copy a frame out of memory that the peer can
   * write to before decoding it.
   *
   * \p bytes needs no particular alignment.
   *
   * @param bytes Buffer to decode.
   * @param protocol Protocol of the receiver.
   */
  [[nodiscard]] static Expected<Decoded, IpcError> Decode(
      std::span<const std::uint8_t> bytes UTILS_LIFETIME_BOUND, const Protocol& protocol) {
    const Expected<FrameHeader, IpcError> header = DecodeHeader(bytes, protocol);
    if (!header) {
      return Unexpected(header.error());
    }

    const std::span<const std::uint8_t> available = bytes.subspan(kFrameHeaderBytes);
    if (available.size() < header->payloadBytes) {
      return Unexpected(
          IpcError{.code = IpcErrorCode::IncompleteFrame,
                   .offset = bytes.size(),
                   .actual = bytes.size(),
                   .expected = std::uint64_t{kFrameHeaderBytes} + header->payloadBytes});
    }

    details::Decoder decoder(available.first(header->payloadBytes), protocol.limits,
                             kFrameHeaderBytes, details::Decoder::ListMode::Validate);
    Decoded result;
    // INVARIANT: DecodeHeader() must reject unknown types, or no error is set for them here.
    const bool decoded = ((header->messageType == Messages::kMessageType &&
                           decoder.decode(result.message.template emplace<Messages>())) ||
                          ...);
    if (!decoded || !decoder.finish("")) {
      return Unexpected(decoder.error());
    }

    result.frameBytes = kFrameHeaderBytes + header->payloadBytes;
    return result;
  }
};

template <typename T>
template <typename Visitor>
Expected<void, IpcError> List<T>::forEach(Visitor&& visitor) const {
  if (items_ != nullptr) {
    for (std::size_t i = 0; i < size_; ++i) {
      visitor(items_[i]);
    }
    return {};
  }

  constexpr std::uint32_t kUnlimited = std::numeric_limits<std::uint32_t>::max();
  details::Decoder decoder(encoded_, MessageLimits{kUnlimited, kUnlimited, kUnlimited}, 0,
                           details::Decoder::ListMode::Skip);
  for (std::size_t i = 0; i < size_; ++i) {
    T element{};
    if (!decoder.decode(element)) {
      return Unexpected(decoder.error());
    }
    visitor(std::as_const(element));
  }
  if (!decoder.finish("")) {
    return Unexpected(decoder.error());
  }
  return {};
}

}  // namespace donner::ipc
