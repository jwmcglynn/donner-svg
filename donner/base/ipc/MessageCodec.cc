#include "donner/base/ipc/MessageCodec.h"

namespace donner::ipc::details {

namespace {

constexpr std::size_t kUint32Bytes = sizeof(std::uint32_t);

/// Reads a value of up to 8 bytes, for any alignment and any host byte order.
std::uint64_t LoadLittleEndian(std::span<const std::uint8_t> bytes) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    value |= std::uint64_t{bytes[i]} << (8 * i);
  }
  return value;
}

void AppendLittleEndian(std::vector<std::uint8_t>& out, std::size_t width, std::uint64_t value) {
  for (std::size_t i = 0; i < width; ++i) {
    out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
  }
}

}  // namespace

Expected<FrameHeader, IpcError> DecodeFrameHeader(std::span<const std::uint8_t> bytes,
                                                  const Protocol& protocol) {
  if (bytes.size() < kFrameHeaderBytes) {
    return Unexpected(IpcError{.code = IpcErrorCode::IncompleteFrame,
                               .offset = bytes.size(),
                               .actual = bytes.size(),
                               .expected = kFrameHeaderBytes});
  }

  const auto word = [&](std::size_t index) {
    return static_cast<std::uint32_t>(
        LoadLittleEndian(bytes.subspan(index * kUint32Bytes, kUint32Bytes)));
  };
  if (word(0) != protocol.magic) {
    return Unexpected(
        IpcError{.code = IpcErrorCode::BadMagic, .actual = word(0), .expected = protocol.magic});
  }
  if (word(1) != protocol.version) {
    return Unexpected(IpcError{.code = IpcErrorCode::UnsupportedVersion,
                               .offset = kUint32Bytes,
                               .actual = word(1),
                               .expected = protocol.version});
  }
  if (word(3) > protocol.limits.maxPayloadBytes) {
    return Unexpected(IpcError{.code = IpcErrorCode::LimitExceeded,
                               .offset = 3 * kUint32Bytes,
                               .actual = word(3),
                               .expected = protocol.limits.maxPayloadBytes});
  }
  return FrameHeader{.messageType = word(2), .payloadBytes = word(3)};
}

void AppendFrameHeader(std::uint32_t messageType, const Protocol& protocol,
                       std::vector<std::uint8_t>& out) {
  AppendLittleEndian(out, kUint32Bytes, protocol.magic);
  AppendLittleEndian(out, kUint32Bytes, protocol.version);
  AppendLittleEndian(out, kUint32Bytes, messageType);
  AppendLittleEndian(out, kUint32Bytes, 0);
}

void PatchUint32(std::vector<std::uint8_t>& out, std::size_t offset, std::size_t value) {
  UTILS_RELEASE_ASSERT(value <= std::numeric_limits<std::uint32_t>::max());
  for (std::size_t i = 0; i < kUint32Bytes; ++i) {
    out[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
  }
}

bool Decoder::finish(std::string_view field) {
  if (remaining() != 0) {
    return fail(IpcErrorCode::TrailingBytes, field, position_, remaining(), 0);
  }
  return true;
}

bool Decoder::readUint(std::string_view field, std::size_t width, std::uint64_t maxValue,
                       std::uint64_t& out) {
  if (remaining() < width) {
    return fail(IpcErrorCode::TruncatedField, field, position_, remaining(), width);
  }
  out = LoadLittleEndian(bytes_.subspan(position_, width));
  if (out > maxValue) {
    return fail(IpcErrorCode::InvalidValue, field, position_, out, maxValue);
  }
  position_ += width;
  return true;
}

bool Decoder::readBytes(std::string_view field, std::uint64_t maxCount,
                        std::span<const std::uint8_t>& out) {
  std::uint64_t count = 0;
  if (!readUint(field, kUint32Bytes, std::numeric_limits<std::uint32_t>::max(), count)) {
    return false;
  }
  if (count > maxCount) {
    return fail(IpcErrorCode::LimitExceeded, field, position_ - kUint32Bytes, count, maxCount);
  }
  if (count > remaining()) {
    return fail(IpcErrorCode::TruncatedField, field, position_, remaining(), count);
  }
  out = bytes_.subspan(position_, static_cast<std::size_t>(count));
  position_ += out.size();
  return true;
}

bool Decoder::readListHeader(std::string_view field, std::uint64_t maxCount,
                             std::uint64_t minElementBytes, ListHeader& out) {
  const std::size_t start = position_;
  constexpr std::uint64_t kMaxUint32 = std::numeric_limits<std::uint32_t>::max();
  std::uint64_t count = 0;
  std::uint64_t encodedBytes = 0;
  if (!readUint(field, kUint32Bytes, kMaxUint32, count) ||
      !readUint(field, kUint32Bytes, kMaxUint32, encodedBytes)) {
    return false;
  }
  if (count > maxCount) {
    return fail(IpcErrorCode::LimitExceeded, field, start, count, maxCount);
  }
  if (listMode_ == ListMode::Validate) {
    if (count > limits_.maxElements - elements_) {
      return fail(IpcErrorCode::LimitExceeded, field, start, elements_ + count,
                  limits_.maxElements);
    }
    elements_ += static_cast<std::uint32_t>(count);
  }
  if (encodedBytes > remaining()) {
    return fail(IpcErrorCode::TruncatedField, field, position_, remaining(), encodedBytes);
  }
  if (count > encodedBytes / minElementBytes) {
    return fail(IpcErrorCode::TruncatedField, field, start, encodedBytes / minElementBytes, count);
  }
  out.count = static_cast<std::uint32_t>(count);
  out.encoded = bytes_.subspan(position_, static_cast<std::size_t>(encodedBytes));
  return true;
}

bool Decoder::enter(std::string_view field) {
  if (depth_ == limits_.maxDepth) {
    return fail(IpcErrorCode::LimitExceeded, field, position_, std::uint64_t{depth_} + 1,
                limits_.maxDepth);
  }
  ++depth_;
  return true;
}

bool Decoder::fail(IpcErrorCode code, std::string_view field, std::size_t position,
                   std::uint64_t actual, std::uint64_t expected) {
  error_ = IpcError{.code = code,
                    .field = field,
                    .offset = baseOffset_ + position,
                    .actual = actual,
                    .expected = expected};
  return false;
}

bool Encoder::reserve(std::string_view field, std::uint64_t count) {
  const std::uint64_t available = limits_.maxPayloadBytes - payloadBytes();
  if (count > available) {
    return fail(IpcErrorCode::LimitExceeded, field, payloadBytes() + count,
                limits_.maxPayloadBytes);
  }
  return true;
}

bool Encoder::writeUint(std::string_view field, std::size_t width, std::uint64_t maxValue,
                        std::uint64_t value) {
  if (value > maxValue) {
    return fail(IpcErrorCode::InvalidValue, field, value, maxValue);
  }
  if (!reserve(field, width)) {
    return false;
  }
  AppendLittleEndian(out_, width, value);
  return true;
}

bool Encoder::writeBytes(std::string_view field, std::uint64_t maxCount,
                         std::span<const std::uint8_t> bytes) {
  if (bytes.size() > maxCount) {
    return fail(IpcErrorCode::LimitExceeded, field, bytes.size(), maxCount);
  }
  if (!reserve(field, std::uint64_t{kUint32Bytes} + bytes.size())) {
    return false;
  }
  AppendLittleEndian(out_, kUint32Bytes, bytes.size());
  out_.insert(out_.end(), bytes.begin(), bytes.end());
  return true;
}

bool Encoder::beginList(std::string_view field, std::uint64_t maxCount, std::size_t count,
                        std::size_t& elementsStart) {
  if (count > maxCount) {
    return fail(IpcErrorCode::LimitExceeded, field, count, maxCount);
  }
  if (count > limits_.maxElements - elements_) {
    return fail(IpcErrorCode::LimitExceeded, field, std::uint64_t{elements_} + count,
                limits_.maxElements);
  }
  elements_ += static_cast<std::uint32_t>(count);
  if (!reserve(field, 2 * kUint32Bytes)) {
    return false;
  }
  AppendLittleEndian(out_, kUint32Bytes, count);
  AppendLittleEndian(out_, kUint32Bytes, 0);
  elementsStart = out_.size();
  return true;
}

void Encoder::endList(std::size_t elementsStart) {
  PatchUint32(out_, elementsStart - kUint32Bytes, out_.size() - elementsStart);
}

bool Encoder::enter(std::string_view field) {
  if (depth_ == limits_.maxDepth) {
    return fail(IpcErrorCode::LimitExceeded, field, std::uint64_t{depth_} + 1, limits_.maxDepth);
  }
  ++depth_;
  return true;
}

bool Encoder::fail(IpcErrorCode code, std::string_view field, std::uint64_t actual,
                   std::uint64_t expected) {
  error_ = IpcError{.code = code,
                    .field = field,
                    .offset = kFrameHeaderBytes + payloadBytes(),
                    .actual = actual,
                    .expected = expected};
  return false;
}

}  // namespace donner::ipc::details
