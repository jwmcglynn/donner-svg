#include "donner/engine/audio/WavWriter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace donner::engine {

namespace {

void AppendU16Le(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
}

void AppendU32Le(std::vector<uint8_t>& out, uint32_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
}

void AppendFourCc(std::vector<uint8_t>& out, const char tag[4]) {
  out.insert(out.end(), tag, tag + 4);
}

int16_t FloatToPcm16(float sample) {
  if (!std::isfinite(sample)) {
    return 0;
  }
  const float clamped = std::clamp(sample, -1.0f, 1.0f);
  const float scaled = std::round(clamped * 32767.0f);
  return static_cast<int16_t>(std::clamp(scaled, -32768.0f, 32767.0f));
}

Expected<void, AudioError> ValidateWavInputs(std::span<const float> interleavedSamples,
                                             uint32_t channels, uint32_t sampleRateHz) {
  if (channels == 0 || channels > 8) {
    return Unexpected(
        AudioError{AudioErrorCode::InvalidArgument, "WAV channel count must be in [1, 8]"});
  }
  if (sampleRateHz == 0 || sampleRateHz > 384000) {
    return Unexpected(
        AudioError{AudioErrorCode::InvalidArgument, "WAV sample rate must be in [1, 384000]"});
  }
  if (interleavedSamples.size() % channels != 0) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument,
                                 "WAV sample count must be a multiple of channel count"});
  }
  return {};
}

void AppendWavSamples(std::vector<uint8_t>& out, std::span<const float> interleavedSamples,
                      WavSampleFormat format) {
  if (format == WavSampleFormat::Pcm16) {
    for (float sample : interleavedSamples) {
      const int16_t pcm = FloatToPcm16(sample);
      AppendU16Le(out, static_cast<uint16_t>(pcm));
    }
    return;
  }

  for (float sample : interleavedSamples) {
    const float clean = std::isfinite(sample) ? sample : 0.0f;
    uint32_t bits = 0;
    std::memcpy(&bits, &clean, sizeof(bits));
    AppendU32Le(out, bits);
  }
}

}  // namespace

Expected<std::vector<uint8_t>, AudioError> EncodeWav(std::span<const float> interleavedSamples,
                                                     uint32_t channels, uint32_t sampleRateHz,
                                                     WavSampleFormat format) {
  if (Expected<void, AudioError> valid =
          ValidateWavInputs(interleavedSamples, channels, sampleRateHz);
      !valid.has_value()) {
    return Unexpected(std::move(valid).error());
  }

  const uint16_t bitsPerSample = (format == WavSampleFormat::Float32) ? 32 : 16;
  const uint16_t audioFormat = (format == WavSampleFormat::Float32) ? 3 : 1;
  const uint16_t bytesPerSample = bitsPerSample / 8;
  const uint16_t blockAlign = static_cast<uint16_t>(channels * bytesPerSample);
  const uint64_t byteRate64 = static_cast<uint64_t>(sampleRateHz) * blockAlign;
  const uint64_t dataBytes64 =
      static_cast<uint64_t>(interleavedSamples.size()) * static_cast<uint64_t>(bytesPerSample);
  constexpr uint64_t kHeaderPayloadOverhead = 36;
  if (byteRate64 > std::numeric_limits<uint32_t>::max() ||
      dataBytes64 > std::numeric_limits<uint32_t>::max() - kHeaderPayloadOverhead) {
    return Unexpected(
        AudioError{AudioErrorCode::LimitExceeded, "WAV output exceeds 32-bit RIFF size limit"});
  }

  const uint32_t dataBytes = static_cast<uint32_t>(dataBytes64);
  const uint32_t riffChunkSize = static_cast<uint32_t>(kHeaderPayloadOverhead + dataBytes64);

  std::vector<uint8_t> out;
  out.reserve(static_cast<size_t>(44 + dataBytes));

  AppendFourCc(out, "RIFF");
  AppendU32Le(out, riffChunkSize);
  AppendFourCc(out, "WAVE");

  AppendFourCc(out, "fmt ");
  AppendU32Le(out, 16);
  AppendU16Le(out, audioFormat);
  AppendU16Le(out, static_cast<uint16_t>(channels));
  AppendU32Le(out, sampleRateHz);
  AppendU32Le(out, static_cast<uint32_t>(byteRate64));
  AppendU16Le(out, blockAlign);
  AppendU16Le(out, bitsPerSample);

  AppendFourCc(out, "data");
  AppendU32Le(out, dataBytes);
  AppendWavSamples(out, interleavedSamples, format);

  return out;
}

Expected<void, AudioError> WriteWavFile(const std::filesystem::path& path,
                                        std::span<const float> interleavedSamples,
                                        uint32_t channels, uint32_t sampleRateHz,
                                        WavSampleFormat format) {
  Expected<std::vector<uint8_t>, AudioError> encoded =
      EncodeWav(interleavedSamples, channels, sampleRateHz, format);
  if (!encoded.has_value()) {
    return Unexpected(std::move(encoded).error());
  }

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file.is_open()) {
    return Unexpected(
        AudioError{AudioErrorCode::WriteFailed, "Failed to open WAV file for writing"});
  }
  file.write(reinterpret_cast<const char*>(encoded->data()),
             static_cast<std::streamsize>(encoded->size()));
  if (!file.good()) {
    return Unexpected(AudioError{AudioErrorCode::WriteFailed, "Failed while writing WAV bytes"});
  }
  return {};
}

}  // namespace donner::engine
