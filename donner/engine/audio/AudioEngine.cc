#include "donner/engine/audio/AudioEngine.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "donner/engine/audio/AudioDecoder.h"
#include "donner/engine/audio/MiniaudioOutput.h"
#include "donner/engine/audio/NullAudioOutput.h"
#include "donner/engine/audio/WebAudioOutput.h"

namespace donner::engine {

namespace {

SoundId MakeSoundId(uint32_t slotIndex, uint32_t generation) {
  const uint64_t raw =
      (static_cast<uint64_t>(generation) << 32) | static_cast<uint64_t>(slotIndex + 1u);
  return SoundId{raw};
}

uint32_t SoundSlotIndex(SoundId id) {
  return static_cast<uint32_t>(id.raw & 0xFFFFFFFFu) - 1u;
}

uint32_t SoundGeneration(SoundId id) {
  return static_cast<uint32_t>(id.raw >> 32);
}

Expected<std::unique_ptr<AudioOutput>, AudioError> CreateOutputBackend(
    const AudioOutputConfig& config) {
  switch (config.type) {
    case AudioOutputType::Null:
      return std::unique_ptr<AudioOutput>(std::make_unique<NullAudioOutput>(config.sampleRateHz));
    case AudioOutputType::Miniaudio:
      return std::unique_ptr<AudioOutput>(std::make_unique<MiniaudioOutput>(config));
    case AudioOutputType::WebAudio:
      return std::unique_ptr<AudioOutput>(std::make_unique<WebAudioOutput>(config));
  }
  return Unexpected(AudioError{AudioErrorCode::InvalidArgument, "Unknown AudioOutputType"});
}

Expected<void, AudioError> ValidatePlayParams(const PlayParams& params) {
  if (!std::isfinite(params.gain) || params.gain < 0.0f) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument, "Play gain must be >= 0"});
  }
  if (!std::isfinite(params.pan)) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument, "Play pan must be finite"});
  }
  if (!std::isfinite(params.pitch) || params.pitch <= 0.0f) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument, "Play pitch must be > 0"});
  }
  if (!std::isfinite(params.startOffsetSeconds) || params.startOffsetSeconds < 0.0) {
    return Unexpected(
        AudioError{AudioErrorCode::InvalidArgument, "Start offset must be finite and >= 0"});
  }
  if (!std::isfinite(params.fadeInSeconds) || params.fadeInSeconds < 0.0f) {
    return Unexpected(
        AudioError{AudioErrorCode::InvalidArgument, "Fade-in duration must be finite and >= 0"});
  }
  return {};
}

Expected<void, AudioError> ValidateMusicParams(const MusicParams& params) {
  if (!std::isfinite(params.gain) || params.gain < 0.0f) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument, "Music gain must be >= 0"});
  }
  if (!std::isfinite(params.pitch) || params.pitch <= 0.0f) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument, "Music pitch must be > 0"});
  }
  if (!std::isfinite(params.fadeInSeconds) || params.fadeInSeconds < 0.0f ||
      !std::isfinite(params.crossFadeSeconds) || params.crossFadeSeconds < 0.0f) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument,
                                 "Music fade durations must be finite and >= 0"});
  }
  return {};
}

AudioCommand BuildMusicStartCommand(VoiceId voiceId, const MusicParams& params,
                                    const DecodedSound* introPtr, const DecodedSound* loopPtr,
                                    bool crossFading) {
  AudioCommand cmd;
  cmd.type = AudioCommandType::StartVoice;
  cmd.voiceId = voiceId;
  cmd.group = AudioGroup::Music;
  cmd.priority = params.priority;
  cmd.value = params.gain;
  cmd.pan = 0.0f;
  cmd.pitch = params.pitch;
  cmd.fadeSeconds = crossFading ? params.crossFadeSeconds : params.fadeInSeconds;
  cmd.sound = (introPtr != nullptr) ? introPtr : loopPtr;
  cmd.chainedLoopSound = (introPtr != nullptr) ? loopPtr : nullptr;
  cmd.flag = (introPtr == nullptr && loopPtr != nullptr);
  return cmd;
}

}  // namespace

Expected<std::unique_ptr<AudioEngine>, AudioError> AudioEngine::Create(
    const AudioEngineConfig& config) {
  Expected<std::unique_ptr<AudioOutput>, AudioError> output = CreateOutputBackend(config.output);
  if (!output.has_value()) {
    return Unexpected(std::move(output).error());
  }
  return CreateWithOutput(std::move(*output), config.loadLimits);
}

Expected<std::unique_ptr<AudioEngine>, AudioError> AudioEngine::CreateWithOutput(
    std::unique_ptr<AudioOutput> output, const AudioLoadLimits& loadLimits) {
  if (output == nullptr) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument, "AudioOutput must not be null"});
  }
  std::unique_ptr<AudioEngine> engine(new AudioEngine(std::move(output), loadLimits));
  if (Expected<void, AudioError> started = engine->output_->start(*engine->mixer_);
      !started.has_value()) {
    return Unexpected(std::move(started).error());
  }
  return engine;
}

AudioEngine::AudioEngine(std::unique_ptr<AudioOutput> output, const AudioLoadLimits& loadLimits)
    : loadLimits_(loadLimits),
      mixer_(std::make_unique<AudioMixer>(output->sampleRateHz())),
      output_(std::move(output)) {
  groups_[AudioGroupIndex(AudioGroup::Music)].voiceLimit = 4;
  groups_[AudioGroupIndex(AudioGroup::Effects)].voiceLimit = 24;
  groups_[AudioGroupIndex(AudioGroup::Voice)].voiceLimit = 4;
}

AudioEngine::~AudioEngine() {
  if (output_) {
    output_->stop();
  }
  retiredSounds_.clear();
  soundSlots_.clear();
}

Expected<SoundId, AudioError> AudioEngine::loadFromMemory(std::span<const uint8_t> bytes,
                                                          AudioFormatHint hint) {
  reclaimRetiredSounds();
  Expected<DecodedSound, AudioError> decoded = DecodeAudioMemory(bytes, loadLimits_, hint);
  if (!decoded.has_value()) {
    return Unexpected(std::move(decoded).error());
  }
  return insertDecodedSound(std::move(*decoded));
}

Expected<SoundId, AudioError> AudioEngine::loadFromFile(const std::filesystem::path& path,
                                                        AudioFormatHint hint) {
  reclaimRetiredSounds();
  Expected<DecodedSound, AudioError> decoded = DecodeAudioFile(path, loadLimits_, hint);
  if (!decoded.has_value()) {
    return Unexpected(std::move(decoded).error());
  }
  return insertDecodedSound(std::move(*decoded));
}

Expected<SoundId, AudioError> AudioEngine::loadPcm(std::span<const float> interleavedSamples,
                                                   uint32_t channels, uint32_t sampleRateHz) {
  reclaimRetiredSounds();
  if (channels != 1u && channels != 2u) {
    return Unexpected(
        AudioError{AudioErrorCode::InvalidArgument, "loadPcm requires 1 or 2 channels"});
  }
  if (sampleRateHz < loadLimits_.minSampleRateHz || sampleRateHz > loadLimits_.maxSampleRateHz) {
    return Unexpected(
        AudioError{AudioErrorCode::LimitExceeded, "PCM sample rate outside configured limits"});
  }
  if (interleavedSamples.empty() || interleavedSamples.size() % channels != 0u) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument,
                                 "PCM sample count must be non-empty and a multiple of channels"});
  }
  const uint64_t frames = static_cast<uint64_t>(interleavedSamples.size() / channels);
  const size_t byteSize = interleavedSamples.size() * sizeof(float);
  if (frames > loadLimits_.maxDecodedFrames || byteSize > loadLimits_.maxDecodedBytes) {
    return Unexpected(
        AudioError{AudioErrorCode::LimitExceeded, "PCM buffer exceeds decoded audio limits"});
  }
  for (float sample : interleavedSamples) {
    if (!std::isfinite(sample)) {
      return Unexpected(
          AudioError{AudioErrorCode::InvalidArgument, "PCM samples must all be finite"});
    }
  }

  DecodedSound decoded;
  decoded.channels = channels;
  decoded.sampleRateHz = sampleRateHz;
  decoded.samples.assign(interleavedSamples.begin(), interleavedSamples.end());
  return insertDecodedSound(std::move(decoded));
}

bool AudioEngine::unload(SoundId id) {
  if (!id.isValid()) {
    return false;
  }
  const uint32_t index = SoundSlotIndex(id);
  const uint32_t generation = SoundGeneration(id);
  if (index >= soundSlots_.size()) {
    return false;
  }
  SoundSlot& slot = soundSlots_[index];
  if (slot.data == nullptr || slot.generation != generation) {
    return false;
  }

  const uint64_t retireEpoch = nextRetireEpoch_++;
  const DecodedSound* rawPtr = slot.data.get();

  AudioCommand cmd;
  cmd.type = AudioCommandType::UnloadSound;
  cmd.sound = rawPtr;
  cmd.epoch = retireEpoch;
  (void)sendCommand(cmd);

  // INVARIANT: Keep unloaded PCM memory alive until the audio thread acknowledges retireEpoch.
  retiredSounds_.push_back(RetiredSound{retireEpoch, std::move(slot.data)});
  slot.generation = (slot.generation == 0xFFFFFFFFu) ? 1u : (slot.generation + 1u);
  --loadedSoundCount_;

  flushIfSynchronous();
  reclaimRetiredSounds();
  return true;
}

std::optional<SoundInfo> AudioEngine::soundInfo(SoundId id) const {
  const DecodedSound* sound = resolveSound(id);
  if (sound == nullptr) {
    return std::nullopt;
  }
  return sound->info();
}

uint32_t AudioEngine::loadedSoundCount() const {
  return loadedSoundCount_;
}

Expected<VoiceId, AudioError> AudioEngine::play(SoundId sound, const PlayParams& params) {
  if (Expected<void, AudioError> valid = ValidatePlayParams(params); !valid.has_value()) {
    return Unexpected(std::move(valid).error());
  }
  const DecodedSound* decoded = resolveSound(sound);
  if (decoded == nullptr) {
    return Unexpected(AudioError{AudioErrorCode::SoundNotFound, "SoundId is not loaded"});
  }

  const VoiceId voiceId = allocateVoiceId();
  AudioCommand cmd;
  cmd.type = AudioCommandType::StartVoice;
  cmd.voiceId = voiceId;
  cmd.group = params.group;
  cmd.priority = params.priority;
  cmd.flag = params.loop;
  cmd.value = params.gain;
  cmd.pan = params.pan;
  cmd.pitch = params.pitch;
  cmd.fadeSeconds = params.fadeInSeconds;
  cmd.startOffsetSeconds = params.startOffsetSeconds;
  cmd.sound = decoded;

  if (!sendCommand(cmd)) {
    return Unexpected(AudioError{AudioErrorCode::CommandQueueFull, "Audio command queue is full"});
  }
  flushIfSynchronous();
  if (output_->isSynchronous() && !mixer_->isVoiceActive(voiceId)) {
    return Unexpected(AudioError{AudioErrorCode::VoiceLimitReached,
                                 "Voice limit reached or start offset past sound end"});
  }
  return voiceId;
}

Expected<VoiceId, AudioError> AudioEngine::playRandom(RandomSoundPicker& picker,
                                                      const PlayParams& params) {
  const SoundId chosen = picker.pick();
  if (!chosen.isValid()) {
    return Unexpected(AudioError{AudioErrorCode::SoundNotFound, "RandomSoundPicker has no sounds"});
  }
  return play(chosen, params);
}

void AudioEngine::stop(VoiceId voice, float fadeOutSeconds) {
  if (!voice.isValid()) {
    return;
  }
  AudioCommand cmd;
  cmd.type = AudioCommandType::StopVoice;
  cmd.voiceId = voice;
  cmd.fadeSeconds = std::max(0.0f, fadeOutSeconds);
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

void AudioEngine::setVoiceGain(VoiceId voice, float gain) {
  if (!voice.isValid() || !std::isfinite(gain)) {
    return;
  }
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetVoiceGain;
  cmd.voiceId = voice;
  cmd.value = std::max(0.0f, gain);
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

void AudioEngine::setVoicePan(VoiceId voice, float pan) {
  if (!voice.isValid() || !std::isfinite(pan)) {
    return;
  }
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetVoicePan;
  cmd.voiceId = voice;
  cmd.value = std::clamp(pan, -1.0f, 1.0f);
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

void AudioEngine::setVoicePitch(VoiceId voice, float pitch) {
  if (!voice.isValid() || !std::isfinite(pitch) || pitch <= 0.0f) {
    return;
  }
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetVoicePitch;
  cmd.voiceId = voice;
  cmd.value = pitch;
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

bool AudioEngine::isPlaying(VoiceId voice) const {
  return mixer_->isVoiceActive(voice);
}

uint32_t AudioEngine::activeVoiceCount() const {
  return mixer_->activeVoiceCount();
}

uint32_t AudioEngine::activeVoiceCount(AudioGroup group) const {
  return mixer_->activeVoiceCount(group);
}

Expected<std::pair<const DecodedSound*, const DecodedSound*>, AudioError>
AudioEngine::resolveMusicTracks(SoundId intro, SoundId loop) const {
  const DecodedSound* introPtr = intro.isValid() ? resolveSound(intro) : nullptr;
  const DecodedSound* loopPtr = loop.isValid() ? resolveSound(loop) : nullptr;
  const bool missingIntro = intro.isValid() && introPtr == nullptr;
  const bool missingLoop = loop.isValid() && loopPtr == nullptr;
  if (missingIntro || missingLoop || (introPtr == nullptr && loopPtr == nullptr)) {
    return Unexpected(AudioError{AudioErrorCode::SoundNotFound,
                                 "Music requires at least one valid loaded intro or loop sound"});
  }
  return std::pair<const DecodedSound*, const DecodedSound*>{introPtr, loopPtr};
}

Expected<VoiceId, AudioError> AudioEngine::playMusic(const MusicParams& params) {
  if (Expected<void, AudioError> valid = ValidateMusicParams(params); !valid.has_value()) {
    return Unexpected(std::move(valid).error());
  }
  Expected<std::pair<const DecodedSound*, const DecodedSound*>, AudioError> tracks =
      resolveMusicTracks(params.intro, params.loop);
  if (!tracks.has_value()) {
    return Unexpected(std::move(tracks).error());
  }

  const bool hasPreviousMusic = isMusicPlaying();
  if (hasPreviousMusic) {
    stop(currentMusicVoice_, params.crossFadeSeconds);
  }

  const VoiceId newMusicVoice = allocateVoiceId();
  const bool crossFading = hasPreviousMusic && params.crossFadeSeconds > 0.0f;
  const AudioCommand cmd =
      BuildMusicStartCommand(newMusicVoice, params, tracks->first, tracks->second, crossFading);
  if (!sendCommand(cmd)) {
    return Unexpected(AudioError{AudioErrorCode::CommandQueueFull, "Audio command queue is full"});
  }
  flushIfSynchronous();
  if (output_->isSynchronous() && !mixer_->isVoiceActive(newMusicVoice)) {
    return Unexpected(AudioError{AudioErrorCode::VoiceLimitReached, "Music voice limit reached"});
  }
  currentMusicVoice_ = newMusicVoice;
  return newMusicVoice;
}

void AudioEngine::stopMusic(float fadeOutSeconds) {
  if (!currentMusicVoice_.isValid()) {
    return;
  }
  stop(currentMusicVoice_, fadeOutSeconds);
  if (fadeOutSeconds <= 0.0f) {
    currentMusicVoice_ = VoiceId::Invalid();
  }
}

void AudioEngine::setMusicGain(float gain) {
  if (currentMusicVoice_.isValid()) {
    setVoiceGain(currentMusicVoice_, gain);
  }
}

void AudioEngine::setMusicPitch(float pitch) {
  if (currentMusicVoice_.isValid()) {
    setVoicePitch(currentMusicVoice_, pitch);
  }
}

VoiceId AudioEngine::currentMusicVoice() const {
  return isMusicPlaying() ? currentMusicVoice_ : VoiceId::Invalid();
}

bool AudioEngine::isMusicPlaying() const {
  return currentMusicVoice_.isValid() && mixer_->isVoiceActive(currentMusicVoice_);
}

void AudioEngine::setGroupVolume(AudioGroup group, float volume) {
  if (!std::isfinite(volume)) {
    return;
  }
  const float clamped = std::max(0.0f, volume);
  groups_[AudioGroupIndex(group)].volume = clamped;
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetGroupVolume;
  cmd.group = group;
  cmd.value = clamped;
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

float AudioEngine::groupVolume(AudioGroup group) const {
  return groups_[AudioGroupIndex(group)].volume;
}

void AudioEngine::setGroupMuted(AudioGroup group, bool muted) {
  groups_[AudioGroupIndex(group)].muted = muted;
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetGroupMuted;
  cmd.group = group;
  cmd.flag = muted;
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

bool AudioEngine::isGroupMuted(AudioGroup group) const {
  return groups_[AudioGroupIndex(group)].muted;
}

void AudioEngine::setGroupPaused(AudioGroup group, bool paused) {
  groups_[AudioGroupIndex(group)].paused = paused;
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetGroupPaused;
  cmd.group = group;
  cmd.flag = paused;
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

bool AudioEngine::isGroupPaused(AudioGroup group) const {
  return groups_[AudioGroupIndex(group)].paused;
}

void AudioEngine::setGroupVoiceLimit(AudioGroup group, uint32_t limit) {
  const uint32_t clamped = std::min(limit, AudioMixer::kMaxVoices);
  groups_[AudioGroupIndex(group)].voiceLimit = clamped;
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetGroupVoiceLimit;
  cmd.group = group;
  cmd.limit = clamped;
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

uint32_t AudioEngine::groupVoiceLimit(AudioGroup group) const {
  return groups_[AudioGroupIndex(group)].voiceLimit;
}

void AudioEngine::stopGroup(AudioGroup group, float fadeOutSeconds) {
  AudioCommand cmd;
  cmd.type = AudioCommandType::StopGroup;
  cmd.group = group;
  cmd.fadeSeconds = std::max(0.0f, fadeOutSeconds);
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

void AudioEngine::setMasterVolume(float volume) {
  if (!std::isfinite(volume)) {
    return;
  }
  masterVolume_ = std::max(0.0f, volume);
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetMasterVolume;
  cmd.value = masterVolume_;
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

void AudioEngine::setMasterMuted(bool muted) {
  masterMuted_ = muted;
  AudioCommand cmd;
  cmd.type = AudioCommandType::SetMasterMuted;
  cmd.flag = muted;
  (void)sendCommand(cmd);
  flushIfSynchronous();
}

void AudioEngine::update() {
  reclaimRetiredSounds();
}

void AudioEngine::notifyUserGesture() {
  if (output_) {
    output_->notifyUserGesture();
  }
}

bool AudioEngine::isOutputUnlocked() const {
  return output_ ? output_->isUnlocked() : false;
}

uint32_t AudioEngine::sampleRateHz() const {
  return mixer_->sampleRateHz();
}

AudioOutputType AudioEngine::outputType() const {
  return output_->type();
}

Expected<void, AudioError> AudioEngine::renderFrames(std::span<float> interleavedStereo) {
  Expected<void, AudioError> rendered = output_->renderFrames(interleavedStereo);
  reclaimRetiredSounds();
  return rendered;
}

Expected<std::vector<float>, AudioError> AudioEngine::renderSeconds(double durationSeconds) {
  if (!std::isfinite(durationSeconds) || durationSeconds < 0.0) {
    return Unexpected(
        AudioError{AudioErrorCode::InvalidArgument, "Render duration must be finite and >= 0"});
  }
  const double rawFrames = std::round(durationSeconds * static_cast<double>(sampleRateHz()));
  constexpr double kMaxOfflineFrames = 48000.0 * 60.0 * 10.0;
  if (rawFrames > kMaxOfflineFrames) {
    return Unexpected(AudioError{AudioErrorCode::LimitExceeded,
                                 "Requested offline render exceeds 10-minute safety limit"});
  }
  const uint64_t frameCount = static_cast<uint64_t>(rawFrames);
  std::vector<float> buffer(static_cast<size_t>(frameCount * 2u), 0.0f);
  if (Expected<void, AudioError> rendered = renderFrames(buffer); !rendered.has_value()) {
    return Unexpected(std::move(rendered).error());
  }
  return buffer;
}

Expected<SoundId, AudioError> AudioEngine::insertDecodedSound(DecodedSound decoded) {
  if (loadedSoundCount_ >= loadLimits_.maxLoadedSounds) {
    return Unexpected(AudioError{AudioErrorCode::LimitExceeded, "maxLoadedSounds limit reached"});
  }

  for (uint32_t i = 0; i < soundSlots_.size(); ++i) {
    if (soundSlots_[i].data == nullptr) {
      soundSlots_[i].data = std::make_unique<DecodedSound>(std::move(decoded));
      ++loadedSoundCount_;
      return MakeSoundId(i, soundSlots_[i].generation);
    }
  }

  const uint32_t index = static_cast<uint32_t>(soundSlots_.size());
  SoundSlot slot;
  slot.generation = 1;
  slot.data = std::make_unique<DecodedSound>(std::move(decoded));
  soundSlots_.push_back(std::move(slot));
  ++loadedSoundCount_;
  return MakeSoundId(index, 1u);
}

const DecodedSound* AudioEngine::resolveSound(SoundId id) const {
  if (!id.isValid()) {
    return nullptr;
  }
  const uint32_t index = SoundSlotIndex(id);
  const uint32_t generation = SoundGeneration(id);
  if (index >= soundSlots_.size()) {
    return nullptr;
  }
  const SoundSlot& slot = soundSlots_[index];
  if (slot.data == nullptr || slot.generation != generation) {
    return nullptr;
  }
  return slot.data.get();
}

VoiceId AudioEngine::allocateVoiceId() {
  return VoiceId{nextVoiceRaw_++};
}

bool AudioEngine::sendCommand(const AudioCommand& command) {
  return mixer_->enqueueCommand(command);
}

void AudioEngine::flushIfSynchronous() {
  if (output_ && output_->isSynchronous()) {
    mixer_->processCommands();
  }
}

void AudioEngine::reclaimRetiredSounds() {
  if (retiredSounds_.empty()) {
    return;
  }
  const uint64_t doneEpoch = mixer_->processedEpoch();
  retiredSounds_.erase(
      std::remove_if(retiredSounds_.begin(), retiredSounds_.end(),
                     [doneEpoch](const RetiredSound& item) { return item.epoch <= doneEpoch; }),
      retiredSounds_.end());
}

}  // namespace donner::engine
