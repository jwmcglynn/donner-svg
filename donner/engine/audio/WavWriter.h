#pragma once
/// @file
/// RIFF WAVE encoder and file writer for offline audio rendering and tests.

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/audio/AudioError.h"

namespace donner::engine {

/// Output sample encoding for generated WAV streams.
enum class WavSampleFormat : uint8_t {
  Pcm16 = 0,    ///< Signed 16-bit little-endian integer PCM.
  Float32 = 1,  ///< IEEE 754 32-bit little-endian floating-point PCM.
};

/**
 * Encodes interleaved float32 samples into a RIFF WAVE byte buffer.
 *
 * @param interleavedSamples Interleaved PCM samples (length must be a multiple of \p channels).
 * @param channels Number of audio channels in `[1, 8]`.
 * @param sampleRateHz Sample rate in Hz in `[1, 384000]`.
 * @param format Output sample encoding format.
 */
Expected<std::vector<uint8_t>, AudioError> EncodeWav(
    std::span<const float> interleavedSamples, uint32_t channels, uint32_t sampleRateHz,
    WavSampleFormat format = WavSampleFormat::Pcm16);

/**
 * Writes interleaved float32 samples to a RIFF WAVE file on disk.
 *
 * @param path Destination file path.
 * @param interleavedSamples Interleaved PCM samples (length must be a multiple of \p channels).
 * @param channels Number of audio channels in `[1, 8]`.
 * @param sampleRateHz Sample rate in Hz in `[1, 384000]`.
 * @param format Output sample encoding format.
 */
Expected<void, AudioError> WriteWavFile(const std::filesystem::path& path,
                                        std::span<const float> interleavedSamples,
                                        uint32_t channels, uint32_t sampleRateHz,
                                        WavSampleFormat format = WavSampleFormat::Pcm16);

}  // namespace donner::engine
