#include "donner/engine/audio/AudioDecoder.h"

#include <miniaudio.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "donner/base/FileUtils.h"

namespace donner::engine {

namespace {

bool HasMagic(std::span<const uint8_t> bytes, size_t offset, const char* magic, size_t len) {
  if (bytes.size() < offset + len) {
    return false;
  }
  return std::memcmp(bytes.data() + offset, magic, len) == 0;
}

bool LooksLikeMp3Header(std::span<const uint8_t> bytes) {
  if (HasMagic(bytes, 0, "ID3", 3)) {
    return true;
  }
  if (bytes.size() < 4) {
    return false;
  }
  // SPEC: ISO/IEC 11172-3 MPEG frame sync: 11 set bits followed by valid version/layer fields.
  const uint8_t b0 = bytes[0];
  const uint8_t b1 = bytes[1];
  const uint8_t b2 = bytes[2];
  if (b0 != 0xFFu || (b1 & 0xE0u) != 0xE0u) {
    return false;
  }
  const uint8_t versionBits = (b1 >> 3) & 0x03u;
  const uint8_t layerBits = (b1 >> 1) & 0x03u;
  const uint8_t bitrateBits = (b2 >> 4) & 0x0Fu;
  const uint8_t sampleRateBits = (b2 >> 2) & 0x03u;
  return versionBits != 0x01u && layerBits == 0x01u && bitrateBits != 0x0Fu &&
         sampleRateBits != 0x03u;
}

ma_encoding_format ToMiniaudioFormat(AudioFormatHint hint) {
  switch (hint) {
    case AudioFormatHint::Wav: return ma_encoding_format_wav;
    case AudioFormatHint::Mp3: return ma_encoding_format_mp3;
    case AudioFormatHint::Ogg: return ma_encoding_format_vorbis;
    case AudioFormatHint::Auto: return ma_encoding_format_unknown;
  }
  return ma_encoding_format_unknown;
}

Expected<void, AudioError> ValidateLimits(const AudioLoadLimits& limits) {
  if (limits.maxEncodedBytes == 0 || limits.maxDecodedFrames == 0 || limits.maxDecodedBytes == 0 ||
      limits.maxChannels == 0 || limits.minSampleRateHz == 0 ||
      limits.minSampleRateHz > limits.maxSampleRateHz) {
    return Unexpected(
        AudioError{AudioErrorCode::InvalidArgument, "Invalid AudioLoadLimits configuration"});
  }
  return {};
}

Expected<void, AudioError> ValidateStreamMetadata(uint32_t channels, uint32_t sampleRateHz,
                                                  const AudioLoadLimits& limits) {
  if (channels == 0 || channels > limits.maxChannels) {
    return Unexpected(
        AudioError{AudioErrorCode::LimitExceeded,
                   "Audio channel count " + std::to_string(channels) + " exceeds limit"});
  }
  if (sampleRateHz < limits.minSampleRateHz || sampleRateHz > limits.maxSampleRateHz) {
    return Unexpected(AudioError{
        AudioErrorCode::LimitExceeded,
        "Audio sample rate " + std::to_string(sampleRateHz) + " Hz is outside allowed range"});
  }
  return {};
}

Expected<void, AudioError> AppendDownmixedChunk(std::vector<float>& destination,
                                                std::span<const float> chunk, uint64_t framesRead,
                                                uint32_t inChannels, uint32_t outChannels) {
  const size_t totalSamples = static_cast<size_t>(framesRead * inChannels);
  for (size_t i = 0; i < totalSamples; ++i) {
    if (!std::isfinite(chunk[i])) {
      return Unexpected(
          AudioError{AudioErrorCode::DecodeFailed, "Decoded audio contains non-finite samples"});
    }
  }

  if (inChannels == outChannels) {
    destination.insert(destination.end(), chunk.begin(), chunk.begin() + totalSamples);
    return {};
  }

  const float scale = 2.0f / static_cast<float>(inChannels);
  for (uint64_t frame = 0; frame < framesRead; ++frame) {
    const size_t base = static_cast<size_t>(frame * inChannels);
    float left = 0.0f;
    float right = 0.0f;
    for (uint32_t ch = 0; ch < inChannels; ++ch) {
      if ((ch & 1u) == 0u) {
        left += chunk[base + ch];
      } else {
        right += chunk[base + ch];
      }
    }
    destination.push_back(left * scale);
    destination.push_back(right * scale);
  }
  return {};
}

struct ScopedDecoder {
  ma_decoder decoder{};
  bool initialized = false;

  ~ScopedDecoder() {
    if (initialized) {
      ma_decoder_uninit(&decoder);
    }
  }
};

uint32_t ReadU32Le(std::span<const uint8_t> bytes, size_t offset) {
  return static_cast<uint32_t>(bytes[offset]) | (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<uint32_t>(bytes[offset + 3]) << 24);
}

Expected<void, AudioError> ValidateWavContainer(std::span<const uint8_t> bytes) {
  if (bytes.size() < 44 || !HasMagic(bytes, 0, "RIFF", 4) || !HasMagic(bytes, 8, "WAVE", 4)) {
    return Unexpected(AudioError{AudioErrorCode::DecodeFailed, "Malformed WAV header"});
  }
  const uint64_t riffEnd = 8ull + static_cast<uint64_t>(ReadU32Le(bytes, 4));
  // INVARIANT: Refuse truncated or lying RIFF/chunk sizes rather than clamping silently.
  if (riffEnd > bytes.size()) {
    return Unexpected(
        AudioError{AudioErrorCode::DecodeFailed, "WAV RIFF chunk size exceeds input buffer"});
  }
  size_t offset = 12;
  bool foundData = false;
  while (offset + 8 <= riffEnd) {
    const uint64_t chunkSize = static_cast<uint64_t>(ReadU32Le(bytes, offset + 4));
    const uint64_t chunkEnd = static_cast<uint64_t>(offset) + 8ull + chunkSize;
    if (chunkEnd > riffEnd) {
      return Unexpected(
          AudioError{AudioErrorCode::DecodeFailed, "WAV subchunk size exceeds RIFF bounds"});
    }
    if (HasMagic(bytes, offset, "data", 4)) {
      foundData = true;
    }
    offset = static_cast<size_t>(chunkEnd + (chunkSize & 1ull));
  }
  if (!foundData) {
    return Unexpected(AudioError{AudioErrorCode::DecodeFailed, "WAV stream missing data chunk"});
  }
  return {};
}

Expected<AudioFormatHint, AudioError> ResolveAndValidateInput(std::span<const uint8_t> bytes,
                                                              const AudioLoadLimits& limits,
                                                              AudioFormatHint hint) {
  if (Expected<void, AudioError> valid = ValidateLimits(limits); !valid.has_value()) {
    return Unexpected(std::move(valid).error());
  }
  if (bytes.empty()) {
    return Unexpected(AudioError{AudioErrorCode::EmptyInput, "Encoded audio input is empty"});
  }
  if (bytes.size() > limits.maxEncodedBytes) {
    return Unexpected(AudioError{AudioErrorCode::LimitExceeded,
                                 "Encoded audio size exceeds maxEncodedBytes limit"});
  }

  const AudioFormatHint effectiveHint =
      (hint == AudioFormatHint::Auto) ? DetectAudioFormat(bytes) : hint;
  if (effectiveHint == AudioFormatHint::Auto) {
    return Unexpected(
        AudioError{AudioErrorCode::UnsupportedFormat, "Unrecognized audio container header"});
  }
  if (effectiveHint == AudioFormatHint::Wav) {
    if (Expected<void, AudioError> wavValid = ValidateWavContainer(bytes); !wavValid.has_value()) {
      return Unexpected(std::move(wavValid).error());
    }
  }
  return effectiveHint;
}

Expected<uint64_t, AudioError> CheckReportedFrames(ma_decoder& decoder, AudioFormatHint format,
                                                   uint64_t maxAllowedFrames) {
  // INVARIANT: Check container-reported length before reserving so lying headers cannot force huge
  // allocations; chunked decoding below still enforces the cap for compressed streams.
  ma_uint64 reportedFrames = 0;
  if (format == AudioFormatHint::Wav &&
      ma_decoder_get_length_in_pcm_frames(&decoder, &reportedFrames) == MA_SUCCESS) {
    if (reportedFrames > maxAllowedFrames) {
      return Unexpected(AudioError{AudioErrorCode::LimitExceeded,
                                   "Reported audio frame count exceeds decoded limit"});
    }
  }
  return static_cast<uint64_t>(reportedFrames);
}

Expected<DecodedSound, AudioError> DecodeBoundedChunks(ma_decoder& decoder, uint32_t inChannels,
                                                       uint32_t outChannels, uint32_t sampleRateHz,
                                                       uint64_t maxAllowedFrames,
                                                       uint64_t reportedFrames) {
  constexpr uint64_t kChunkFrames = 4096;
  std::vector<float> chunkBuffer(static_cast<size_t>(kChunkFrames * inChannels));

  DecodedSound decoded;
  decoded.channels = outChannels;
  decoded.sampleRateHz = sampleRateHz;
  if (reportedFrames > 0 && reportedFrames <= maxAllowedFrames) {
    decoded.samples.reserve(static_cast<size_t>(reportedFrames * outChannels));
  }

  uint64_t totalFrames = 0;
  while (true) {
    ma_uint64 framesRead = 0;
    const ma_result readResult =
        ma_decoder_read_pcm_frames(&decoder, chunkBuffer.data(), kChunkFrames, &framesRead);
    if (readResult != MA_SUCCESS && readResult != MA_AT_END) {
      return Unexpected(
          AudioError{AudioErrorCode::DecodeFailed, "Error while decoding audio stream"});
    }
    if (framesRead == 0) {
      break;
    }
    if (framesRead > maxAllowedFrames - totalFrames) {
      return Unexpected(
          AudioError{AudioErrorCode::LimitExceeded,
                     "Decoded audio stream exceeds maxDecodedFrames/maxDecodedBytes"});
    }
    if (Expected<void, AudioError> appended =
            AppendDownmixedChunk(decoded.samples, chunkBuffer, framesRead, inChannels, outChannels);
        !appended.has_value()) {
      return Unexpected(std::move(appended).error());
    }
    totalFrames += framesRead;
    if (readResult == MA_AT_END) {
      break;
    }
  }

  if (totalFrames == 0) {
    return Unexpected(
        AudioError{AudioErrorCode::DecodeFailed, "Decoded audio stream produced zero PCM frames"});
  }
  return decoded;
}

}  // namespace

AudioFormatHint DetectAudioFormat(std::span<const uint8_t> bytes) {
  if (HasMagic(bytes, 0, "RIFF", 4) && HasMagic(bytes, 8, "WAVE", 4)) {
    return AudioFormatHint::Wav;
  }
  if (HasMagic(bytes, 0, "OggS", 4)) {
    return AudioFormatHint::Ogg;
  }
  if (LooksLikeMp3Header(bytes)) {
    return AudioFormatHint::Mp3;
  }
  return AudioFormatHint::Auto;
}

Expected<DecodedSound, AudioError> DecodeAudioMemory(std::span<const uint8_t> bytes,
                                                     const AudioLoadLimits& limits,
                                                     AudioFormatHint hint) {
  Expected<AudioFormatHint, AudioError> format = ResolveAndValidateInput(bytes, limits, hint);
  if (!format.has_value()) {
    return Unexpected(std::move(format).error());
  }

  ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0);
  config.encodingFormat = ToMiniaudioFormat(*format);

  ScopedDecoder scoped;
  const ma_result initResult =
      ma_decoder_init_memory(bytes.data(), bytes.size(), &config, &scoped.decoder);
  if (initResult != MA_SUCCESS) {
    return Unexpected(
        AudioError{AudioErrorCode::DecodeFailed, "Failed to initialize audio decoder"});
  }
  scoped.initialized = true;

  const uint32_t inChannels = scoped.decoder.outputChannels;
  const uint32_t sampleRateHz = scoped.decoder.outputSampleRate;
  if (Expected<void, AudioError> meta = ValidateStreamMetadata(inChannels, sampleRateHz, limits);
      !meta.has_value()) {
    return Unexpected(std::move(meta).error());
  }

  const uint32_t outChannels = (inChannels == 1u) ? 1u : 2u;
  const uint64_t bytesPerOutFrame = static_cast<uint64_t>(outChannels) * sizeof(float);
  const uint64_t maxFramesByBytes =
      static_cast<uint64_t>(limits.maxDecodedBytes) / bytesPerOutFrame;
  const uint64_t maxAllowedFrames = std::min(limits.maxDecodedFrames, maxFramesByBytes);
  if (maxAllowedFrames == 0) {
    return Unexpected(AudioError{AudioErrorCode::LimitExceeded, "Decoded audio budget is zero"});
  }

  Expected<uint64_t, AudioError> reportedFrames =
      CheckReportedFrames(scoped.decoder, *format, maxAllowedFrames);
  if (!reportedFrames.has_value()) {
    return Unexpected(std::move(reportedFrames).error());
  }

  return DecodeBoundedChunks(scoped.decoder, inChannels, outChannels, sampleRateHz,
                             maxAllowedFrames, *reportedFrames);
}

Expected<DecodedSound, AudioError> DecodeAudioFile(const std::filesystem::path& path,
                                                   const AudioLoadLimits& limits,
                                                   AudioFormatHint hint) {
  if (Expected<void, AudioError> valid = ValidateLimits(limits); !valid.has_value()) {
    return Unexpected(std::move(valid).error());
  }

  const FileReadResult readResult = ReadFileBounded(path, limits.maxEncodedBytes);
  if (const auto* error = std::get_if<FileReadError>(&readResult)) {
    const AudioErrorCode code = (*error == FileReadError::TooLarge)
                                    ? AudioErrorCode::LimitExceeded
                                    : AudioErrorCode::FileReadFailed;
    return Unexpected(AudioError{code, FileReadErrorMessage(*error)});
  }

  const std::string& contents = std::get<std::string>(readResult);
  const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(contents.data()),
                                       contents.size());
  return DecodeAudioMemory(bytes, limits, hint);
}

}  // namespace donner::engine
