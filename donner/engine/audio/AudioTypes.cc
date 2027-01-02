#include "donner/engine/audio/AudioTypes.h"

#include <algorithm>
#include <cmath>

namespace donner::engine {

std::ostream& operator<<(std::ostream& os, SoundId id) {
  return os << "SoundId(" << id.raw << ")";
}

std::ostream& operator<<(std::ostream& os, VoiceId id) {
  return os << "VoiceId(" << id.raw << ")";
}

std::ostream& operator<<(std::ostream& os, AudioGroup group) {
  switch (group) {
    case AudioGroup::Music: return os << "Music";
    case AudioGroup::Effects: return os << "Effects";
    case AudioGroup::Voice: return os << "Voice";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, AudioFormatHint hint) {
  switch (hint) {
    case AudioFormatHint::Auto: return os << "Auto";
    case AudioFormatHint::Wav: return os << "Wav";
    case AudioFormatHint::Mp3: return os << "Mp3";
    case AudioFormatHint::Ogg: return os << "Ogg";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, const SoundInfo& info) {
  return os << "SoundInfo{frames=" << info.frameCount << ", sampleRateHz=" << info.sampleRateHz
            << ", channels=" << info.channels << "}";
}

std::ostream& operator<<(std::ostream& os, const AudioMetrics& metrics) {
  return os << "AudioMetrics{peak=" << metrics.peak << ", leftPeak=" << metrics.leftPeak
            << ", rightPeak=" << metrics.rightPeak << ", rms=" << metrics.rms
            << ", hasSignal=" << metrics.hasSignal
            << ", startTimeSeconds=" << metrics.startTimeSeconds
            << ", activeDurationSeconds=" << metrics.activeDurationSeconds << "}";
}

AudioMetrics MeasureAudio(std::span<const float> interleavedStereo, uint32_t sampleRateHz,
                          float silenceThreshold) {
  AudioMetrics metrics;
  metrics.totalFrames = static_cast<uint64_t>(interleavedStereo.size() / 2);
  if (metrics.totalFrames == 0) {
    return metrics;
  }

  double sumSquares = 0.0;
  for (uint64_t frame = 0; frame < metrics.totalFrames; ++frame) {
    const float left = interleavedStereo[frame * 2];
    const float right = interleavedStereo[frame * 2 + 1];
    const float absLeft = std::fabs(left);
    const float absRight = std::fabs(right);
    const float framePeak = std::max(absLeft, absRight);

    metrics.leftPeak = std::max(metrics.leftPeak, absLeft);
    metrics.rightPeak = std::max(metrics.rightPeak, absRight);
    metrics.peak = std::max(metrics.peak, framePeak);
    sumSquares += static_cast<double>(left) * left + static_cast<double>(right) * right;

    if (framePeak > silenceThreshold) {
      if (!metrics.hasSignal) {
        metrics.hasSignal = true;
        metrics.firstNonSilentFrame = frame;
      }
      metrics.lastNonSilentFrame = frame + 1;
    }
  }

  metrics.rms =
      static_cast<float>(std::sqrt(sumSquares / static_cast<double>(metrics.totalFrames * 2)));
  if (metrics.hasSignal && sampleRateHz > 0) {
    metrics.startTimeSeconds =
        static_cast<double>(metrics.firstNonSilentFrame) / static_cast<double>(sampleRateHz);
    metrics.activeDurationSeconds =
        static_cast<double>(metrics.lastNonSilentFrame - metrics.firstNonSilentFrame) /
        static_cast<double>(sampleRateHz);
  }
  return metrics;
}

double EstimateFrequencyHz(std::span<const float> interleavedStereo, uint32_t sampleRateHz) {
  const uint64_t totalFrames = static_cast<uint64_t>(interleavedStereo.size() / 2);
  if (totalFrames < 4 || sampleRateHz == 0) {
    return 0.0;
  }

  uint64_t crossingCount = 0;
  double firstCrossing = 0.0;
  double lastCrossing = 0.0;
  float prev = 0.5f * (interleavedStereo[0] + interleavedStereo[1]);

  for (uint64_t frame = 1; frame < totalFrames; ++frame) {
    const float curr = 0.5f * (interleavedStereo[frame * 2] + interleavedStereo[frame * 2 + 1]);
    if (prev <= 0.0f && curr > 0.0f) {
      const double denom = static_cast<double>(curr) - static_cast<double>(prev);
      const double frac = denom > 0.0 ? (-static_cast<double>(prev) / denom) : 0.0;
      const double pos = static_cast<double>(frame - 1) + frac;
      if (crossingCount == 0) {
        firstCrossing = pos;
      }
      lastCrossing = pos;
      ++crossingCount;
    }
    prev = curr;
  }

  if (crossingCount < 2 || lastCrossing <= firstCrossing) {
    return 0.0;
  }
  const double periods = static_cast<double>(crossingCount - 1);
  const double spanSeconds = (lastCrossing - firstCrossing) / static_cast<double>(sampleRateHz);
  return periods / spanSeconds;
}

}  // namespace donner::engine
