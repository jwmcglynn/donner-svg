#include "donner/engine/net/Frame.h"

#include <algorithm>

namespace donner::engine {

namespace {

bool IsValidFrameType(std::uint8_t raw) {
  return raw >= static_cast<std::uint8_t>(FrameType::Data) &&
         raw <= static_cast<std::uint8_t>(FrameType::Ack);
}

std::uint32_t EffectiveMaxPayload(const FrameLimits& limits) {
  return std::min(limits.maxPayloadBytes, kHardMaxFramePayloadBytes);
}

void WriteBe16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void WriteBe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 24u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void WriteBe64(std::vector<std::uint8_t>& out, std::uint64_t value) {
  WriteBe32(out, static_cast<std::uint32_t>((value >> 32u) & 0xFFFFFFFFu));
  WriteBe32(out, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
}

std::uint16_t ReadBe16(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8u) |
                                    static_cast<std::uint16_t>(bytes[offset + 1]));
}

std::uint32_t ReadBe32(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return (static_cast<std::uint32_t>(bytes[offset]) << 24u) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 16u) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 8u) |
         static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::uint64_t ReadBe64(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return (static_cast<std::uint64_t>(ReadBe32(bytes, offset)) << 32u) |
         static_cast<std::uint64_t>(ReadBe32(bytes, offset + 4));
}

bool ValidateUtf8Sequence(std::span<const std::uint8_t> data, std::size_t& index) {
  const std::uint8_t first = data[index];
  if (first < 0x80u) {
    ++index;
    return first != 0x00u;
  }
  if ((first & 0xE0u) == 0xC0u) {
    if (index + 1 >= data.size() || (data[index + 1] & 0xC0u) != 0x80u) {
      return false;
    }
    const std::uint32_t cp =
        ((static_cast<std::uint32_t>(first & 0x1Fu)) << 6u) | (data[index + 1] & 0x3Fu);
    index += 2;
    return cp >= 0x80u;
  }
  if ((first & 0xF0u) == 0xE0u) {
    if (index + 2 >= data.size() || (data[index + 1] & 0xC0u) != 0x80u ||
        (data[index + 2] & 0xC0u) != 0x80u) {
      return false;
    }
    const std::uint32_t cp = ((static_cast<std::uint32_t>(first & 0x0Fu)) << 12u) |
                             ((static_cast<std::uint32_t>(data[index + 1] & 0x3Fu)) << 6u) |
                             (data[index + 2] & 0x3Fu);
    index += 3;
    return cp >= 0x800u && (cp < 0xD800u || cp > 0xDFFFu);
  }
  if ((first & 0xF8u) == 0xF0u) {
    if (index + 3 >= data.size() || (data[index + 1] & 0xC0u) != 0x80u ||
        (data[index + 2] & 0xC0u) != 0x80u || (data[index + 3] & 0xC0u) != 0x80u) {
      return false;
    }
    const std::uint32_t cp = ((static_cast<std::uint32_t>(first & 0x07u)) << 18u) |
                             ((static_cast<std::uint32_t>(data[index + 1] & 0x3Fu)) << 12u) |
                             ((static_cast<std::uint32_t>(data[index + 2] & 0x3Fu)) << 6u) |
                             (data[index + 3] & 0x3Fu);
    index += 4;
    return cp >= 0x10000u && cp <= 0x10FFFFu;
  }
  return false;
}

}  // namespace

std::ostream& operator<<(std::ostream& os, FrameType type) {
  switch (type) {
    case FrameType::Data: return os << "Data";
    case FrameType::Ping: return os << "Ping";
    case FrameType::Pong: return os << "Pong";
    case FrameType::Resume: return os << "Resume";
    case FrameType::ResumeAck: return os << "ResumeAck";
    case FrameType::Ack: return os << "Ack";
  }
  return os << "Unknown";
}

Expected<std::vector<std::uint8_t>, NetError> EncodeFrame(const Frame& frame,
                                                          const FrameLimits& limits) {
  if (frame.version != kFrameProtocolVersion) {
    return Unexpected(MakeNetError(NetErrorCode::UnsupportedVersion, "Unsupported frame version"));
  }
  if (!IsValidFrameType(static_cast<std::uint8_t>(frame.type))) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Invalid frame type"));
  }
  if (frame.flags != 0) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Reserved frame flags must be 0"));
  }

  const std::uint32_t maxPayload = EffectiveMaxPayload(limits);
  if (frame.payload.size() > maxPayload) {
    return Unexpected(MakeNetError(NetErrorCode::FrameTooLarge, "Frame payload exceeds limit"));
  }

  std::vector<std::uint8_t> out;
  out.reserve(kFrameHeaderBytes + frame.payload.size());
  out.push_back(frame.version);
  out.push_back(static_cast<std::uint8_t>(frame.type));
  WriteBe16(out, frame.flags);
  WriteBe32(out, frame.sequence);
  WriteBe32(out, static_cast<std::uint32_t>(frame.payload.size()));
  out.insert(out.end(), frame.payload.begin(), frame.payload.end());
  return out;
}

Expected<Frame, NetError> DecodeFrame(std::span<const std::uint8_t> bytes,
                                      const FrameLimits& limits) {
  if (bytes.size() < kFrameHeaderBytes) {
    return Unexpected(MakeNetError(NetErrorCode::PayloadTruncated, "Frame header truncated"));
  }

  const std::uint8_t version = bytes[0];
  if (version != kFrameProtocolVersion) {
    return Unexpected(MakeNetError(NetErrorCode::UnsupportedVersion, "Unsupported frame version"));
  }

  const std::uint8_t rawType = bytes[1];
  if (!IsValidFrameType(rawType)) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Unknown frame type"));
  }

  const std::uint16_t flags = ReadBe16(bytes, 2);
  if (flags != 0) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Non-zero reserved frame flags"));
  }

  const std::uint32_t sequence = ReadBe32(bytes, 4);
  const std::uint32_t payloadLength = ReadBe32(bytes, 8);
  // INVARIANT: Check payload length against configured and hard caps before allocating memory.
  if (payloadLength > EffectiveMaxPayload(limits)) {
    return Unexpected(MakeNetError(NetErrorCode::FrameTooLarge, "Frame payload exceeds limit"));
  }
  if (bytes.size() - kFrameHeaderBytes != payloadLength) {
    return Unexpected(
        MakeNetError(NetErrorCode::PayloadTruncated, "Frame length does not match byte count"));
  }

  Frame frame;
  frame.version = version;
  frame.type = static_cast<FrameType>(rawType);
  frame.flags = flags;
  frame.sequence = sequence;
  frame.payload.assign(bytes.begin() + static_cast<std::ptrdiff_t>(kFrameHeaderBytes), bytes.end());
  return frame;
}

std::vector<std::uint8_t> EncodeResumePayload(const ResumePayload& resume) {
  std::vector<std::uint8_t> out;
  out.reserve(kResumePayloadBytes);
  WriteBe64(out, resume.sessionToken);
  WriteBe32(out, resume.lastReceivedSeq);
  return out;
}

Expected<ResumePayload, NetError> DecodeResumePayload(std::span<const std::uint8_t> bytes) {
  if (bytes.size() != kResumePayloadBytes) {
    return Unexpected(MakeNetError(NetErrorCode::ProtocolError, "Invalid resume payload length"));
  }
  return ResumePayload{ReadBe64(bytes, 0), ReadBe32(bytes, 8)};
}

bool IsValidUtf8(std::span<const std::uint8_t> data) {
  std::size_t index = 0;
  while (index < data.size()) {
    if (!ValidateUtf8Sequence(data, index)) {
      return false;
    }
  }
  return true;
}

}  // namespace donner::engine
