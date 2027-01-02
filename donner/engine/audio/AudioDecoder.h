#pragma once
/// @file
/// Bounded WAV, MP3, and OGG Vorbis audio decoder backed by miniaudio and stb_vorbis.

#include <cstdint>
#include <filesystem>
#include <span>

#include "donner/base/Expected.h"
#include "donner/engine/audio/AudioError.h"
#include "donner/engine/audio/AudioTypes.h"

namespace donner::engine {

/**
 * Decodes WAV, MP3, or OGG Vorbis bytes from memory into normalized mono or stereo float32 PCM.
 *
 * All size, frame, channel, and sample-rate bounds in \p limits are enforced before committing
 * memory. Malformed streams, unsupported containers, and non-finite decoded samples are rejected.
 *
 * @param bytes Encoded audio bytes.
 * @param limits Safety limits for untrusted input.
 * @param hint Optional container format hint (\ref AudioFormatHint::Auto detects from header).
 */
Expected<DecodedSound, AudioError> DecodeAudioMemory(std::span<const uint8_t> bytes,
                                                     const AudioLoadLimits& limits = {},
                                                     AudioFormatHint hint = AudioFormatHint::Auto);

/**
 * Reads and decodes a WAV, MP3, or OGG Vorbis file from disk using bounded file I/O.
 *
 * @param path File path to read.
 * @param limits Safety limits for untrusted input.
 * @param hint Optional container format hint.
 */
Expected<DecodedSound, AudioError> DecodeAudioFile(const std::filesystem::path& path,
                                                   const AudioLoadLimits& limits = {},
                                                   AudioFormatHint hint = AudioFormatHint::Auto);

/**
 * Detects the audio container format from magic header bytes.
 *
 * @param bytes Encoded audio header bytes.
 */
AudioFormatHint DetectAudioFormat(std::span<const uint8_t> bytes);

}  // namespace donner::engine
