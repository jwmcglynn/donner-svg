#include "donner/engine/audio/AudioMixer.h"

#include <algorithm>
#include <cmath>

namespace donner::engine {

namespace {

constexpr float kMinPitch = 0.0625f;
constexpr float kMaxPitch = 16.0f;

struct StereoSample {
  float left = 0.0f;
  float right = 0.0f;
};

StereoSample ReadFrame(const DecodedSound& sound, uint64_t frameIndex) noexcept {
  if (sound.channels == 1u) {
    const float value = sound.samples[static_cast<size_t>(frameIndex)];
    return StereoSample{value, value};
  }
  const size_t base = static_cast<size_t>(frameIndex * 2u);
  return StereoSample{sound.samples[base], sound.samples[base + 1u]};
}

StereoSample SampleVoiceInterpolated(const DecodedSound& sound,
                                     const DecodedSound* chainedLoopSound, bool loop,
                                     double framePosition) noexcept {
  const uint64_t frameCount = sound.frameCount();
  const uint64_t index0 = static_cast<uint64_t>(framePosition);
  const float frac = static_cast<float>(framePosition - static_cast<double>(index0));
  const StereoSample s0 = ReadFrame(sound, index0);

  StereoSample s1 = s0;
  if (index0 + 1u < frameCount) {
    s1 = ReadFrame(sound, index0 + 1u);
  } else if (loop) {
    s1 = ReadFrame(sound, 0);
  } else if (chainedLoopSound != nullptr && chainedLoopSound->frameCount() > 0) {
    s1 = ReadFrame(*chainedLoopSound, 0);
  }

  return StereoSample{
      s0.left + (s1.left - s0.left) * frac,
      s0.right + (s1.right - s0.right) * frac,
  };
}

void ComputePanGains(float pan, float& leftGain, float& rightGain) noexcept {
  const float clamped = std::clamp(pan, -1.0f, 1.0f);
  leftGain = clamped <= 0.0f ? 1.0f : 1.0f - clamped;
  rightGain = clamped >= 0.0f ? 1.0f : 1.0f + clamped;
}

bool AdvanceFadeEnvelope(float& fadeGain, float fadeStartGain, float fadeTarget,
                         uint64_t& fadeElapsedFrames, uint64_t& fadeTotalFrames,
                         bool stopOnFadeComplete) noexcept {
  if (fadeTotalFrames == 0) {
    return false;
  }
  ++fadeElapsedFrames;
  if (fadeElapsedFrames >= fadeTotalFrames) {
    fadeGain = fadeTarget;
    fadeElapsedFrames = 0;
    fadeTotalFrames = 0;
    return stopOnFadeComplete;
  }
  const double t = static_cast<double>(fadeElapsedFrames) / static_cast<double>(fadeTotalFrames);
  fadeGain = static_cast<float>(static_cast<double>(fadeStartGain) +
                                (static_cast<double>(fadeTarget) - fadeStartGain) * t);
  return false;
}

bool ResolveInitialPosition(const DecodedSound*& sound, const DecodedSound*& chainedLoopSound,
                            bool& loop, double startOffsetSeconds, double& framePosition) noexcept {
  const double offsetSeconds = std::max(0.0, startOffsetSeconds);
  framePosition = offsetSeconds * static_cast<double>(sound->sampleRateHz);
  const double frameCount = static_cast<double>(sound->frameCount());

  if (framePosition < frameCount) {
    return true;
  }
  if (loop) {
    framePosition = std::fmod(framePosition, frameCount);
    return true;
  }
  if (chainedLoopSound != nullptr && chainedLoopSound->frameCount() > 0) {
    const double excessSeconds =
        (framePosition - frameCount) / static_cast<double>(sound->sampleRateHz);
    sound = chainedLoopSound;
    chainedLoopSound = nullptr;
    loop = true;
    const double loopFrames = static_cast<double>(sound->frameCount());
    framePosition = std::fmod(excessSeconds * static_cast<double>(sound->sampleRateHz), loopFrames);
    return true;
  }
  return false;
}

}  // namespace

AudioMixer::AudioMixer(uint32_t sampleRateHz)
    : sampleRateHz_(sampleRateHz > 0 ? sampleRateHz : 48000) {
  groups_[AudioGroupIndex(AudioGroup::Music)].voiceLimit = 4;
  groups_[AudioGroupIndex(AudioGroup::Effects)].voiceLimit = 24;
  groups_[AudioGroupIndex(AudioGroup::Voice)].voiceLimit = 4;
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    publishedVoiceIds_[i].store(0, std::memory_order_relaxed);
    publishedVoiceGroups_[i].store(0, std::memory_order_relaxed);
  }
}

bool AudioMixer::enqueueCommand(const AudioCommand& command) noexcept {
  return commandQueue_.push(command);
}

void AudioMixer::processCommands() noexcept {
  AudioCommand cmd;
  while (commandQueue_.pop(cmd)) {
    applyCommand(cmd);
  }
}

void AudioMixer::renderFrames(std::span<float> interleavedStereo) noexcept {
  processCommands();

  const uint64_t frameCount = static_cast<uint64_t>(interleavedStereo.size() / 2u);
  const size_t sampleCount = static_cast<size_t>(frameCount * 2u);
  std::fill_n(interleavedStereo.data(), sampleCount, 0.0f);

  if (frameCount == 0) {
    return;
  }

  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    if (!voices_[i].active) {
      continue;
    }
    const GroupState& group = groups_[AudioGroupIndex(voices_[i].group)];
    if (group.paused) {
      continue;
    }
    const float effectiveGroupGain =
        (masterMuted_ || group.muted) ? 0.0f : (masterVolume_ * group.volume);
    mixVoice(i, interleavedStereo, frameCount, effectiveGroupGain);
  }

  totalFramesRendered_.fetch_add(frameCount, std::memory_order_release);
}

bool AudioMixer::isVoiceActive(VoiceId id) const noexcept {
  if (!id.isValid()) {
    return false;
  }
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    if (publishedVoiceIds_[i].load(std::memory_order_acquire) == id.raw) {
      return true;
    }
  }
  return false;
}

uint32_t AudioMixer::activeVoiceCount() const noexcept {
  uint32_t count = 0;
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    if (publishedVoiceIds_[i].load(std::memory_order_acquire) != 0) {
      ++count;
    }
  }
  return count;
}

uint32_t AudioMixer::activeVoiceCount(AudioGroup group) const noexcept {
  const uint8_t target = static_cast<uint8_t>(group);
  uint32_t count = 0;
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    if (publishedVoiceIds_[i].load(std::memory_order_acquire) != 0 &&
        publishedVoiceGroups_[i].load(std::memory_order_relaxed) == target) {
      ++count;
    }
  }
  return count;
}

void AudioMixer::applyCommand(const AudioCommand& cmd) noexcept {
  if (static_cast<uint8_t>(cmd.type) <= static_cast<uint8_t>(AudioCommandType::SetVoicePitch)) {
    applyVoiceCommand(cmd);
  } else {
    applyControlCommand(cmd);
  }
}

void AudioMixer::applyVoiceCommand(const AudioCommand& cmd) noexcept {
  if (cmd.type == AudioCommandType::StartVoice) {
    applyStartVoice(cmd);
    return;
  }
  if (cmd.type == AudioCommandType::StopVoice) {
    applyStopVoice(cmd.voiceId, cmd.fadeSeconds);
    return;
  }
  const int32_t slot = findVoiceSlotById(cmd.voiceId);
  if (slot < 0) {
    return;
  }
  VoiceSlot& voice = voices_[static_cast<size_t>(slot)];
  if (cmd.type == AudioCommandType::SetVoiceGain) {
    voice.gain = std::max(0.0f, cmd.value);
  } else if (cmd.type == AudioCommandType::SetVoicePan) {
    voice.pan = std::clamp(cmd.value, -1.0f, 1.0f);
  } else if (cmd.type == AudioCommandType::SetVoicePitch) {
    voice.pitch = std::clamp(cmd.value, kMinPitch, kMaxPitch);
  }
}

void AudioMixer::applyControlCommand(const AudioCommand& cmd) noexcept {
  switch (cmd.type) {
    case AudioCommandType::SetGroupVolume:
      groups_[AudioGroupIndex(cmd.group)].volume = std::max(0.0f, cmd.value);
      return;
    case AudioCommandType::SetGroupMuted:
      groups_[AudioGroupIndex(cmd.group)].muted = cmd.flag;
      return;
    case AudioCommandType::SetGroupPaused:
      groups_[AudioGroupIndex(cmd.group)].paused = cmd.flag;
      return;
    case AudioCommandType::SetGroupVoiceLimit:
      groups_[AudioGroupIndex(cmd.group)].voiceLimit = std::min(cmd.limit, kMaxVoices);
      return;
    case AudioCommandType::StopGroup: applyStopGroup(cmd.group, cmd.fadeSeconds); return;
    case AudioCommandType::SetMasterVolume: masterVolume_ = std::max(0.0f, cmd.value); return;
    case AudioCommandType::SetMasterMuted: masterMuted_ = cmd.flag; return;
    case AudioCommandType::UnloadSound: applyUnloadSound(cmd.sound, cmd.epoch); return;
    case AudioCommandType::Barrier:
      processedEpoch_.store(cmd.epoch, std::memory_order_release);
      return;
    default: return;
  }
}

void AudioMixer::applyStartVoice(const AudioCommand& cmd) noexcept {
  if (!cmd.voiceId.isValid() || cmd.sound == nullptr || cmd.sound->frameCount() == 0) {
    return;
  }

  const DecodedSound* sound = cmd.sound;
  const DecodedSound* chainedLoop = cmd.chainedLoopSound;
  bool loop = cmd.flag;
  double framePosition = 0.0;
  if (!ResolveInitialPosition(sound, chainedLoop, loop, cmd.startOffsetSeconds, framePosition)) {
    return;
  }

  const int32_t slotIndex = findSlotForVoice(cmd.group, cmd.priority);
  if (slotIndex < 0) {
    return;
  }

  VoiceSlot& slot = voices_[static_cast<size_t>(slotIndex)];
  slot = VoiceSlot{};
  slot.active = true;
  slot.id = cmd.voiceId;
  slot.group = cmd.group;
  slot.priority = cmd.priority;
  slot.startSequence = nextStartSequence_++;
  slot.sound = sound;
  slot.chainedLoopSound = chainedLoop;
  slot.framePosition = framePosition;
  slot.gain = std::max(0.0f, cmd.value);
  slot.pan = std::clamp(cmd.pan, -1.0f, 1.0f);
  slot.pitch = std::clamp(cmd.pitch, kMinPitch, kMaxPitch);
  slot.loop = loop;

  if (cmd.fadeSeconds > 0.0f) {
    const uint64_t fadeFrames = static_cast<uint64_t>(
        std::max(1.0, std::round(static_cast<double>(cmd.fadeSeconds) * sampleRateHz_)));
    slot.fadeGain = 0.0f;
    slot.fadeStartGain = 0.0f;
    slot.fadeTarget = 1.0f;
    slot.fadeElapsedFrames = 0;
    slot.fadeTotalFrames = fadeFrames;
    slot.stopOnFadeComplete = false;
  }

  publishSlotState(static_cast<uint32_t>(slotIndex));
}

void AudioMixer::applyStopVoice(VoiceId id, float fadeOutSeconds) noexcept {
  const int32_t slotIndex = findVoiceSlotById(id);
  if (slotIndex < 0) {
    return;
  }
  beginFadeOut(voices_[static_cast<size_t>(slotIndex)], static_cast<uint32_t>(slotIndex),
               fadeOutSeconds);
}

void AudioMixer::applyStopGroup(AudioGroup group, float fadeOutSeconds) noexcept {
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    if (voices_[i].active && voices_[i].group == group) {
      beginFadeOut(voices_[i], i, fadeOutSeconds);
    }
  }
}

void AudioMixer::applyUnloadSound(const DecodedSound* target, uint64_t epoch) noexcept {
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    if (voices_[i].active &&
        (voices_[i].sound == target || voices_[i].chainedLoopSound == target)) {
      deactivateSlot(i);
    }
  }
  processedEpoch_.store(epoch, std::memory_order_release);
}

int32_t AudioMixer::findSlotForVoice(AudioGroup group, uint8_t priority) const noexcept {
  const uint32_t groupLimit = groups_[AudioGroupIndex(group)].voiceLimit;
  if (groupLimit == 0) {
    return -1;
  }

  uint32_t groupCount = 0;
  int32_t firstFree = -1;
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    if (!voices_[i].active) {
      if (firstFree < 0) {
        firstFree = static_cast<int32_t>(i);
      }
      continue;
    }
    if (voices_[i].group == group) {
      ++groupCount;
    }
  }

  if (groupCount >= groupLimit) {
    return findStealCandidate(/*filterGroup=*/true, group, priority);
  }
  if (firstFree >= 0) {
    return firstFree;
  }
  return findStealCandidate(/*filterGroup=*/false, group, priority);
}

int32_t AudioMixer::findStealCandidate(bool filterGroup, AudioGroup group,
                                       uint8_t priority) const noexcept {
  int32_t bestSlot = -1;
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    const VoiceSlot& candidate = voices_[i];
    if (!candidate.active || (filterGroup && candidate.group != group)) {
      continue;
    }
    if (candidate.priority > priority) {
      continue;
    }
    if (bestSlot < 0) {
      bestSlot = static_cast<int32_t>(i);
      continue;
    }
    const VoiceSlot& best = voices_[static_cast<size_t>(bestSlot)];
    const bool candidateBetter =
        (candidate.stopOnFadeComplete != best.stopOnFadeComplete)
            ? candidate.stopOnFadeComplete
            : (candidate.priority != best.priority ? candidate.priority < best.priority
                                                   : candidate.startSequence < best.startSequence);
    if (candidateBetter) {
      bestSlot = static_cast<int32_t>(i);
    }
  }
  return bestSlot;
}

int32_t AudioMixer::findVoiceSlotById(VoiceId id) const noexcept {
  if (!id.isValid()) {
    return -1;
  }
  for (uint32_t i = 0; i < kMaxVoices; ++i) {
    if (voices_[i].active && voices_[i].id == id) {
      return static_cast<int32_t>(i);
    }
  }
  return -1;
}

void AudioMixer::deactivateSlot(uint32_t index) noexcept {
  voices_[index] = VoiceSlot{};
  publishSlotState(index);
}

void AudioMixer::publishSlotState(uint32_t index) noexcept {
  const VoiceSlot& slot = voices_[index];
  publishedVoiceGroups_[index].store(static_cast<uint8_t>(slot.group), std::memory_order_relaxed);
  publishedVoiceIds_[index].store(slot.active ? slot.id.raw : 0, std::memory_order_release);
}

void AudioMixer::beginFadeOut(VoiceSlot& slot, uint32_t slotIndex, float fadeOutSeconds) noexcept {
  if (fadeOutSeconds <= 0.0f || slot.fadeGain <= 0.0f) {
    deactivateSlot(slotIndex);
    return;
  }
  const uint64_t fadeFrames = static_cast<uint64_t>(
      std::max(1.0, std::round(static_cast<double>(fadeOutSeconds) * sampleRateHz_)));
  slot.fadeStartGain = slot.fadeGain;
  slot.fadeTarget = 0.0f;
  slot.fadeElapsedFrames = 0;
  slot.fadeTotalFrames = fadeFrames;
  slot.stopOnFadeComplete = true;
}

bool AudioMixer::advanceVoicePosition(VoiceSlot& slot, double step) noexcept {
  slot.framePosition += step;
  while (slot.framePosition >= static_cast<double>(slot.sound->frameCount())) {
    const double frameCount = static_cast<double>(slot.sound->frameCount());
    if (slot.loop) {
      slot.framePosition -= frameCount;
      continue;
    }
    if (slot.chainedLoopSound != nullptr && slot.chainedLoopSound->frameCount() > 0) {
      const double excessSeconds =
          (slot.framePosition - frameCount) / static_cast<double>(slot.sound->sampleRateHz);
      slot.sound = slot.chainedLoopSound;
      slot.chainedLoopSound = nullptr;
      slot.loop = true;
      slot.framePosition = excessSeconds * static_cast<double>(slot.sound->sampleRateHz);
      continue;
    }
    return false;
  }
  return true;
}

void AudioMixer::mixVoice(uint32_t slotIndex, std::span<float> interleavedStereo,
                          uint64_t frameCount, float groupGain) noexcept {
  VoiceSlot& slot = voices_[slotIndex];
  float leftPan = 1.0f;
  float rightPan = 1.0f;
  ComputePanGains(slot.pan, leftPan, rightPan);

  const float baseGain = slot.gain * groupGain;

  for (uint64_t frame = 0; frame < frameCount; ++frame) {
    const double step =
        (static_cast<double>(slot.sound->sampleRateHz) / static_cast<double>(sampleRateHz_)) *
        static_cast<double>(slot.pitch);

    if (baseGain > 0.0f) {
      const StereoSample sample = SampleVoiceInterpolated(*slot.sound, slot.chainedLoopSound,
                                                          slot.loop, slot.framePosition);
      const float frameGain = baseGain * slot.fadeGain;
      interleavedStereo[static_cast<size_t>(frame * 2u)] += sample.left * frameGain * leftPan;
      interleavedStereo[static_cast<size_t>(frame * 2u + 1u)] +=
          sample.right * frameGain * rightPan;
    }

    const bool fadeEnded =
        AdvanceFadeEnvelope(slot.fadeGain, slot.fadeStartGain, slot.fadeTarget,
                            slot.fadeElapsedFrames, slot.fadeTotalFrames, slot.stopOnFadeComplete);
    if (fadeEnded || !advanceVoicePosition(slot, step)) {
      deactivateSlot(slotIndex);
      return;
    }
  }
}

}  // namespace donner::engine
