#pragma once
/// @file
/// Offline audio event-script parser and renderer used by the audio_render tool and tests.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/audio/AudioError.h"
#include "donner/engine/audio/AudioTypes.h"

namespace donner::engine {

/// Result of rendering an offline audio event script into stereo float32 PCM.
struct RenderedAudioScript {
  std::vector<float> samples;  //!< Interleaved stereo float32 PCM samples.
  uint32_t sampleRateHz = 48000;
};

/// Options controlling offline event-script rendering.
struct EventScriptRenderOptions {
  uint32_t sampleRateOverrideHz = 0;      //!< Non-zero overrides script `sample_rate`.
  double durationOverrideSeconds = -1.0;  //!< >= 0 overrides script `duration`.
  std::filesystem::path assetBaseDir;     //!< Base directory for relative `load` paths.
  AudioLoadLimits loadLimits;             //!< Untrusted asset loading limits.
};

/**
 * Parses and renders a text audio event script to interleaved stereo float32 PCM using Null output.
 *
 * Supported directives (one per line, `#` comments allowed):
 * - `sample_rate <hz>`
 * - `duration <seconds>`
 * - `load <alias> <path>`
 * - `tone <alias> <freq_hz> <duration_s> [amp]`
 * - `play <time_s> <alias> [group=...] [gain=...] [pan=...] [pitch=...] [priority=...] [loop=0|1]
 *   [offset=...] [fade_in=...] [voice=...]`
 * - `stop <time_s> <voice_alias> [fade_out=...]`
 * - `music <time_s> <intro|none> <loop|none> [gain=...] [pitch=...] [fade_in=...] [crossfade=...]`
 * - `stop_music <time_s> [fade_out=...]`
 * - `group_volume <time_s> <group> <volume>`
 * - `group_mute <time_s> <group> <0|1>`
 * - `group_pause <time_s> <group> <0|1>`
 * - `group_limit <time_s> <group> <limit>`
 *
 * @param scriptText Event script source text.
 * @param options Render overrides, asset base path, and safety limits.
 */
Expected<RenderedAudioScript, AudioError> RenderAudioEventScript(
    std::string_view scriptText, const EventScriptRenderOptions& options = {});

}  // namespace donner::engine
