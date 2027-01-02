#include "donner/engine/core/InputRecording.h"

#include <bit>
#include <cmath>
#include <utility>

#include "donner/base/ParseDiagnostic.h"

namespace donner::engine {
namespace {

constexpr std::string_view kMagic = "DNIR";
constexpr uint32_t kVersion = 1;

ParseDiagnostic Error(std::string_view message, size_t offset) {
  return ParseDiagnostic::Error(RcString(message), FileOffset::Offset(offset));
}

void PutU64(std::string& out, uint64_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
  }
}

class Reader {
public:
  explicit Reader(std::string_view bytes) : bytes_(bytes) {}

  bool read(int count, uint64_t& out) {
    if (bytes_.size() - offset_ < static_cast<size_t>(count)) {
      return false;
    }
    out = 0;
    for (int i = 0; i < count; ++i) {
      out |= static_cast<uint64_t>(static_cast<uint8_t>(bytes_[offset_ + i])) << (8 * i);
    }
    offset_ += static_cast<size_t>(count);
    return true;
  }

  bool readBytes(size_t count, std::string_view& out) {
    if (bytes_.size() - offset_ < count) {
      return false;
    }
    out = bytes_.substr(offset_, count);
    offset_ += count;
    return true;
  }

  size_t offset() const { return offset_; }
  size_t remaining() const { return bytes_.size() - offset_; }

private:
  std::string_view bytes_;
  size_t offset_ = 0;
};

}  // namespace

InputRecording::InputRecording(std::vector<std::string> actionNames)
    : names_(std::move(actionNames)) {}

bool InputRecording::append(const ActionFrame& frame) {
  if (frames_.size() >= kMaxFrames) {
    return false;
  }
  ActionFrame stored = frame;
  stored.values.resize(names_.size(), 0.0f);
  frames_.push_back(std::move(stored));
  return true;
}

ActionFrame InputRecording::frame(size_t index) const {
  if (index < frames_.size()) {
    return frames_[index];
  }
  ActionFrame empty;
  empty.values.resize(names_.size(), 0.0f);
  return empty;
}

std::string InputRecording::serialize() const {
  std::string out(kMagic);
  PutU64(out, kVersion, 4);
  PutU64(out, names_.size(), 4);
  for (const std::string& name : names_) {
    PutU64(out, name.size(), 2);
    out += name;
  }
  PutU64(out, frames_.size(), 8);
  for (const ActionFrame& frame : frames_) {
    out.push_back(frame.pointerValid ? 1 : 0);
    PutU64(out, std::bit_cast<uint64_t>(frame.pointer.x), 8);
    PutU64(out, std::bit_cast<uint64_t>(frame.pointer.y), 8);
    for (const float value : frame.values) {
      PutU64(out, std::bit_cast<uint32_t>(value), 4);
    }
  }
  return out;
}

ParseResult<InputRecording> InputRecording::Deserialize(std::string_view bytes) {
  if (bytes.size() > kMaxBytes) {
    return Error("input recording is too large", 0);
  }
  Reader reader(bytes);
  std::string_view magic;
  if (!reader.readBytes(kMagic.size(), magic) || magic != kMagic) {
    return Error("not an input recording", 0);
  }
  uint64_t version = 0;
  if (!reader.read(4, version) || version != kVersion) {
    return Error("unsupported input recording version", reader.offset());
  }
  uint64_t actionCount = 0;
  if (!reader.read(4, actionCount) || actionCount > InputMap::kMaxActions) {
    return Error("too many actions in input recording", reader.offset());
  }

  InputRecording recording;
  recording.names_.reserve(actionCount);
  for (uint64_t i = 0; i < actionCount; ++i) {
    uint64_t length = 0;
    std::string_view name;
    if (!reader.read(2, length) || length == 0 || length > InputMap::kMaxNameLength ||
        !reader.readBytes(length, name)) {
      return Error("invalid action name in input recording", reader.offset());
    }
    recording.names_.emplace_back(name);
  }

  uint64_t frameCount = 0;
  if (!reader.read(8, frameCount) || frameCount > kMaxFrames) {
    return Error("too many frames in input recording", reader.offset());
  }
  const uint64_t frameBytes = 17 + 4 * actionCount;
  if (reader.remaining() != frameCount * frameBytes) {
    return Error("input recording size does not match its frame count", reader.offset());
  }

  recording.frames_.reserve(frameCount);
  for (uint64_t i = 0; i < frameCount; ++i) {
    ActionFrame frame;
    uint64_t flag = 0;
    uint64_t x = 0;
    uint64_t y = 0;
    reader.read(1, flag);
    reader.read(8, x);
    reader.read(8, y);
    if (flag > 1) {
      return Error("invalid pointer flag in input recording", reader.offset());
    }
    frame.pointerValid = flag == 1;
    frame.pointer = Vector2d(std::bit_cast<double>(x), std::bit_cast<double>(y));
    if (!std::isfinite(frame.pointer.x) || !std::isfinite(frame.pointer.y)) {
      return Error("non-finite pointer in input recording", reader.offset());
    }
    frame.values.resize(actionCount);
    for (uint64_t a = 0; a < actionCount; ++a) {
      uint64_t bits = 0;
      reader.read(4, bits);
      const float value = std::bit_cast<float>(static_cast<uint32_t>(bits));
      if (!std::isfinite(value)) {
        return Error("non-finite action value in input recording", reader.offset());
      }
      frame.values[a] = value;
    }
    recording.frames_.push_back(std::move(frame));
  }
  return recording;
}

}  // namespace donner::engine
