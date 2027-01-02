#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <vector>

#include "donner/engine/audio/AudioEngine.h"
#include "donner/engine/audio/AudioTypes.h"

namespace donner::engine {

namespace {

using testing::DoubleNear;
using testing::Eq;
using testing::FloatNear;
using testing::Gt;
using testing::Lt;

constexpr uint32_t kSampleRate = 48000;
constexpr double kTwoPi = 6.28318530717958647692;

std::unique_ptr<AudioEngine> CreateNullEngine(uint32_t sampleRateHz = kSampleRate) {
  AudioEngineConfig config;
  config.output.type = AudioOutputType::Null;
  config.output.sampleRateHz = sampleRateHz;
  Expected<std::unique_ptr<AudioEngine>, AudioError> engine = AudioEngine::Create(config);
  EXPECT_TRUE(engine.has_value());
  return std::move(*engine);
}

SoundId LoadSine(AudioEngine& engine, double freqHz, double durationSeconds, float amplitude = 1.0f,
                 uint32_t sampleRateHz = kSampleRate) {
  const uint64_t frames = static_cast<uint64_t>(std::round(durationSeconds * sampleRateHz));
  std::vector<float> samples(static_cast<size_t>(frames), 0.0f);
  for (uint64_t i = 0; i < frames; ++i) {
    samples[static_cast<size_t>(i)] =
        amplitude * static_cast<float>(std::sin(kTwoPi * freqHz * static_cast<double>(i) /
                                                static_cast<double>(sampleRateHz)));
  }
  Expected<SoundId, AudioError> id = engine.loadPcm(samples, 1u, sampleRateHz);
  EXPECT_TRUE(id.has_value());
  return *id;
}

SoundId LoadConstant(AudioEngine& engine, float value, double durationSeconds,
                     uint32_t sampleRateHz = kSampleRate) {
  const uint64_t frames = static_cast<uint64_t>(std::round(durationSeconds * sampleRateHz));
  std::vector<float> samples(static_cast<size_t>(frames), value);
  Expected<SoundId, AudioError> id = engine.loadPcm(samples, 1u, sampleRateHz);
  EXPECT_TRUE(id.has_value());
  return *id;
}

TEST(AudioMixerTests, PeakStartTimeAndDurationNumbers) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  const SoundId tone = LoadSine(*engine, 440.0, 0.20, 0.8f);

  std::vector<float> total(static_cast<size_t>(kSampleRate * 0.50) * 2u, 0.0f);
  const size_t offsetSamples = static_cast<size_t>(kSampleRate * 0.10) * 2u;

  ASSERT_TRUE(engine->renderFrames(std::span<float>(total.data(), offsetSamples)).has_value());

  PlayParams params;
  params.gain = 0.5f;
  Expected<VoiceId, AudioError> voice = engine->play(tone, params);
  ASSERT_TRUE(voice.has_value()) << voice.error();
  EXPECT_TRUE(engine->isPlaying(*voice));

  ASSERT_TRUE(engine
                  ->renderFrames(
                      std::span<float>(total.data() + offsetSamples, total.size() - offsetSamples))
                  .has_value());
  EXPECT_FALSE(engine->isPlaying(*voice));

  const AudioMetrics metrics = MeasureAudio(total, kSampleRate);
  EXPECT_TRUE(metrics.hasSignal);
  EXPECT_THAT(metrics.peak, FloatNear(0.4f, 0.01f));
  EXPECT_THAT(metrics.startTimeSeconds, DoubleNear(0.10, 0.001));
  EXPECT_THAT(metrics.activeDurationSeconds, DoubleNear(0.20, 0.002));
}

TEST(AudioMixerTests, PanRoutesLeftCenterRightAccurately) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  const SoundId dc = LoadConstant(*engine, 0.5f, 0.05);

  PlayParams leftParams;
  leftParams.pan = -1.0f;
  ASSERT_TRUE(engine->play(dc, leftParams).has_value());
  Expected<std::vector<float>, AudioError> leftBuf = engine->renderSeconds(0.05);
  ASSERT_TRUE(leftBuf.has_value());
  const AudioMetrics leftMetrics = MeasureAudio(*leftBuf, kSampleRate);
  EXPECT_THAT(leftMetrics.leftPeak, FloatNear(0.5f, 1e-4f));
  EXPECT_THAT(leftMetrics.rightPeak, FloatNear(0.0f, 1e-6f));

  PlayParams rightParams;
  rightParams.pan = 1.0f;
  ASSERT_TRUE(engine->play(dc, rightParams).has_value());
  Expected<std::vector<float>, AudioError> rightBuf = engine->renderSeconds(0.05);
  ASSERT_TRUE(rightBuf.has_value());
  const AudioMetrics rightMetrics = MeasureAudio(*rightBuf, kSampleRate);
  EXPECT_THAT(rightMetrics.leftPeak, FloatNear(0.0f, 1e-6f));
  EXPECT_THAT(rightMetrics.rightPeak, FloatNear(0.5f, 1e-4f));

  PlayParams midRight;
  midRight.pan = 0.5f;
  ASSERT_TRUE(engine->play(dc, midRight).has_value());
  Expected<std::vector<float>, AudioError> midBuf = engine->renderSeconds(0.05);
  ASSERT_TRUE(midBuf.has_value());
  const AudioMetrics midMetrics = MeasureAudio(*midBuf, kSampleRate);
  EXPECT_THAT(midMetrics.leftPeak, FloatNear(0.25f, 1e-4f));
  EXPECT_THAT(midMetrics.rightPeak, FloatNear(0.5f, 1e-4f));
}

TEST(AudioMixerTests, PitchScalesFrequencyAndDuration) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  const SoundId tone = LoadSine(*engine, 440.0, 0.20, 0.5f);

  PlayParams fast;
  fast.pitch = 2.0f;
  ASSERT_TRUE(engine->play(tone, fast).has_value());
  Expected<std::vector<float>, AudioError> fastBuf = engine->renderSeconds(0.25);
  ASSERT_TRUE(fastBuf.has_value());
  const AudioMetrics fastMetrics = MeasureAudio(*fastBuf, kSampleRate);
  EXPECT_THAT(fastMetrics.activeDurationSeconds, DoubleNear(0.10, 0.002));
  const std::span<const float> activeSlice(fastBuf->data(),
                                           static_cast<size_t>(kSampleRate * 0.09) * 2u);
  EXPECT_THAT(EstimateFrequencyHz(activeSlice, kSampleRate), DoubleNear(880.0, 15.0));

  PlayParams slow;
  slow.pitch = 0.5f;
  ASSERT_TRUE(engine->play(tone, slow).has_value());
  Expected<std::vector<float>, AudioError> slowBuf = engine->renderSeconds(0.45);
  ASSERT_TRUE(slowBuf.has_value());
  const AudioMetrics slowMetrics = MeasureAudio(*slowBuf, kSampleRate);
  EXPECT_THAT(slowMetrics.activeDurationSeconds, DoubleNear(0.40, 0.002));
  const std::span<const float> slowSlice(slowBuf->data(),
                                         static_cast<size_t>(kSampleRate * 0.35) * 2u);
  EXPECT_THAT(EstimateFrequencyHz(slowSlice, kSampleRate), DoubleNear(220.0, 10.0));
}

TEST(AudioMixerTests, LoopAndStartOffsetWorkAccurately) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  // First 0.10s at amplitude 0.2, second 0.10s at amplitude 0.8.
  std::vector<float> twoPart(static_cast<size_t>(kSampleRate * 0.20), 0.2f);
  std::fill(twoPart.begin() + static_cast<size_t>(kSampleRate * 0.10), twoPart.end(), 0.8f);
  Expected<SoundId, AudioError> clip = engine->loadPcm(twoPart, 1u, kSampleRate);
  ASSERT_TRUE(clip.has_value());

  PlayParams offsetParams;
  offsetParams.startOffsetSeconds = 0.10;
  ASSERT_TRUE(engine->play(*clip, offsetParams).has_value());
  Expected<std::vector<float>, AudioError> offsetBuf = engine->renderSeconds(0.20);
  ASSERT_TRUE(offsetBuf.has_value());
  const AudioMetrics offsetMetrics = MeasureAudio(*offsetBuf, kSampleRate);
  EXPECT_THAT(offsetMetrics.peak, FloatNear(0.8f, 1e-4f));
  EXPECT_THAT(offsetMetrics.activeDurationSeconds, DoubleNear(0.10, 0.002));

  const SoundId shortConst = LoadConstant(*engine, 0.6f, 0.05);
  PlayParams loopParams;
  loopParams.loop = true;
  Expected<VoiceId, AudioError> loopVoice = engine->play(shortConst, loopParams);
  ASSERT_TRUE(loopVoice.has_value());
  Expected<std::vector<float>, AudioError> loopBuf = engine->renderSeconds(0.25);
  ASSERT_TRUE(loopBuf.has_value());
  EXPECT_TRUE(engine->isPlaying(*loopVoice));
  const AudioMetrics loopMetrics = MeasureAudio(*loopBuf, kSampleRate);
  EXPECT_THAT(loopMetrics.peak, FloatNear(0.6f, 1e-4f));
  EXPECT_THAT(loopMetrics.rms, FloatNear(0.6f, 1e-4f));
  EXPECT_THAT(loopMetrics.activeDurationSeconds, DoubleNear(0.25, 0.001));
}

TEST(AudioMixerTests, MusicIntroChainsSampleAccuratelyIntoLoop) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  const SoundId intro = LoadConstant(*engine, 0.3f, 0.10);
  const SoundId loop = LoadConstant(*engine, 0.7f, 0.10);

  MusicParams music;
  music.intro = intro;
  music.loop = loop;
  Expected<VoiceId, AudioError> voice = engine->playMusic(music);
  ASSERT_TRUE(voice.has_value()) << voice.error();

  Expected<std::vector<float>, AudioError> partIntro = engine->renderSeconds(0.10);
  Expected<std::vector<float>, AudioError> partLoop1 = engine->renderSeconds(0.10);
  Expected<std::vector<float>, AudioError> partLoop2 = engine->renderSeconds(0.15);
  ASSERT_TRUE(partIntro.has_value());
  ASSERT_TRUE(partLoop1.has_value());
  ASSERT_TRUE(partLoop2.has_value());
  EXPECT_TRUE(engine->isMusicPlaying());

  EXPECT_THAT(MeasureAudio(*partIntro, kSampleRate).rms, FloatNear(0.3f, 1e-3f));
  EXPECT_THAT(MeasureAudio(*partLoop1, kSampleRate).rms, FloatNear(0.7f, 1e-3f));
  EXPECT_THAT(MeasureAudio(*partLoop2, kSampleRate).rms, FloatNear(0.7f, 1e-3f));
}

TEST(AudioMixerTests, MusicCrossFadeAndStopWithFade) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  const SoundId trackA = LoadConstant(*engine, 0.8f, 0.10);
  const SoundId trackB = LoadConstant(*engine, 0.4f, 0.10);

  MusicParams first;
  first.loop = trackA;
  Expected<VoiceId, AudioError> voiceA = engine->playMusic(first);
  ASSERT_TRUE(voiceA.has_value());
  ASSERT_TRUE(engine->renderSeconds(0.05).has_value());

  MusicParams second;
  second.loop = trackB;
  second.crossFadeSeconds = 0.20f;
  Expected<VoiceId, AudioError> voiceB = engine->playMusic(second);
  ASSERT_TRUE(voiceB.has_value());

  // Halfway through the 0.20s crossfade, both tracks are active and sum to ~0.5*0.8 + 0.5*0.4 =
  // 0.6.
  Expected<std::vector<float>, AudioError> halfCross = engine->renderSeconds(0.10);
  ASSERT_TRUE(halfCross.has_value());
  EXPECT_TRUE(engine->isPlaying(*voiceA));
  EXPECT_TRUE(engine->isPlaying(*voiceB));
  const float midpointSample = (*halfCross)[halfCross->size() - 2u];
  EXPECT_THAT(midpointSample, FloatNear(0.6f, 0.02f));

  // After remaining 0.12s, track A has finished fading out and only track B at 0.4 remains.
  Expected<std::vector<float>, AudioError> afterCross = engine->renderSeconds(0.12);
  ASSERT_TRUE(afterCross.has_value());
  EXPECT_FALSE(engine->isPlaying(*voiceA));
  EXPECT_TRUE(engine->isPlaying(*voiceB));
  const float steadySample = (*afterCross)[afterCross->size() - 2u];
  EXPECT_THAT(steadySample, FloatNear(0.4f, 1e-3f));

  // Stop music with a 0.10s fade-out.
  engine->stopMusic(0.10f);
  Expected<std::vector<float>, AudioError> fadeOut = engine->renderSeconds(0.10);
  ASSERT_TRUE(fadeOut.has_value());
  EXPECT_FALSE(engine->isPlaying(*voiceB));
  const float startFade = (*fadeOut)[0];
  const float midFade = (*fadeOut)[(fadeOut->size() / 4u) * 2u];
  const float endFade = (*fadeOut)[fadeOut->size() - 2u];
  EXPECT_THAT(startFade, FloatNear(0.4f, 0.01f));
  EXPECT_THAT(midFade, FloatNear(0.2f, 0.02f));
  EXPECT_THAT(endFade, Lt(0.01f));
}

TEST(AudioMixerTests, GroupsVolumeMuteAndPauseBehaveIndependently) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  const SoundId effectSound = LoadConstant(*engine, 0.8f, 0.20);
  const SoundId voiceSound = LoadConstant(*engine, 0.4f, 0.20);

  engine->setGroupVolume(AudioGroup::Effects, 0.5f);
  engine->setGroupMuted(AudioGroup::Voice, true);

  PlayParams sfxParams;
  sfxParams.group = AudioGroup::Effects;
  Expected<VoiceId, AudioError> sfxVoice = engine->play(effectSound, sfxParams);
  ASSERT_TRUE(sfxVoice.has_value());

  PlayParams voiceParams;
  voiceParams.group = AudioGroup::Voice;
  Expected<VoiceId, AudioError> voiceHandle = engine->play(voiceSound, voiceParams);
  ASSERT_TRUE(voiceHandle.has_value());

  // Render 0.05s: Effects scaled to 0.4, Voice muted (still advancing).
  Expected<std::vector<float>, AudioError> slice1 = engine->renderSeconds(0.05);
  ASSERT_TRUE(slice1.has_value());
  EXPECT_THAT(MeasureAudio(*slice1, kSampleRate).peak, FloatNear(0.4f, 1e-4f));

  // Pause Effects and render 0.16s: Effects freezes silently while muted Voice finishes.
  engine->setGroupPaused(AudioGroup::Effects, true);
  Expected<std::vector<float>, AudioError> pausedSlice = engine->renderSeconds(0.16);
  ASSERT_TRUE(pausedSlice.has_value());
  EXPECT_FALSE(MeasureAudio(*pausedSlice, kSampleRate).hasSignal);
  EXPECT_TRUE(engine->isPlaying(*sfxVoice));
  EXPECT_FALSE(engine->isPlaying(*voiceHandle));

  // Unpause Effects: it plays its remaining 0.15s and then finishes.
  engine->setGroupPaused(AudioGroup::Effects, false);
  Expected<std::vector<float>, AudioError> resumedSlice = engine->renderSeconds(0.20);
  ASSERT_TRUE(resumedSlice.has_value());
  EXPECT_FALSE(engine->isPlaying(*sfxVoice));
  const AudioMetrics resumedMetrics = MeasureAudio(*resumedSlice, kSampleRate);
  EXPECT_THAT(resumedMetrics.peak, FloatNear(0.4f, 1e-4f));
  EXPECT_THAT(resumedMetrics.activeDurationSeconds, DoubleNear(0.15, 0.002));
}

TEST(AudioMixerTests, GroupVoiceLimitsAndPriorityStealing) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  engine->setGroupVoiceLimit(AudioGroup::Effects, 2);
  const SoundId sound = LoadConstant(*engine, 0.5f, 0.50);

  PlayParams p50;
  p50.group = AudioGroup::Effects;
  p50.priority = 50;
  Expected<VoiceId, AudioError> v1 = engine->play(sound, p50);
  ASSERT_TRUE(v1.has_value());

  PlayParams p100 = p50;
  p100.priority = 100;
  Expected<VoiceId, AudioError> v2 = engine->play(sound, p100);
  ASSERT_TRUE(v2.has_value());
  EXPECT_THAT(engine->activeVoiceCount(AudioGroup::Effects), Eq(2u));

  // Strictly lower priority cannot steal either active voice.
  PlayParams p20 = p50;
  p20.priority = 20;
  Expected<VoiceId, AudioError> rejected = engine->play(sound, p20);
  ASSERT_FALSE(rejected.has_value());
  EXPECT_THAT(rejected.error().code, Eq(AudioErrorCode::VoiceLimitReached));
  EXPECT_TRUE(engine->isPlaying(*v1));
  EXPECT_TRUE(engine->isPlaying(*v2));

  // Priority 80 steals v1 (priority 50), leaving v2 and v3 active.
  PlayParams p80 = p50;
  p80.priority = 80;
  Expected<VoiceId, AudioError> v3 = engine->play(sound, p80);
  ASSERT_TRUE(v3.has_value());
  EXPECT_FALSE(engine->isPlaying(*v1));
  EXPECT_TRUE(engine->isPlaying(*v2));
  EXPECT_TRUE(engine->isPlaying(*v3));
  EXPECT_THAT(engine->activeVoiceCount(AudioGroup::Effects), Eq(2u));

  // Equal priority 100 steals v3 (priority 80), leaving v2 and v4 active.
  Expected<VoiceId, AudioError> v4 = engine->play(sound, p100);
  ASSERT_TRUE(v4.has_value());
  EXPECT_FALSE(engine->isPlaying(*v3));
  EXPECT_TRUE(engine->isPlaying(*v2));
  EXPECT_TRUE(engine->isPlaying(*v4));

  // Tie-break on equal priority 100 steals oldest (v2).
  Expected<VoiceId, AudioError> v5 = engine->play(sound, p100);
  ASSERT_TRUE(v5.has_value());
  EXPECT_FALSE(engine->isPlaying(*v2));
  EXPECT_TRUE(engine->isPlaying(*v4));
  EXPECT_TRUE(engine->isPlaying(*v5));
}

TEST(AudioMixerTests, LiveVoiceAndMasterControlsAndStopGroupFade) {
  std::unique_ptr<AudioEngine> engine = CreateNullEngine();
  const SoundId dc = LoadConstant(*engine, 1.0f, 0.20);

  PlayParams params;
  params.group = AudioGroup::Effects;
  params.loop = true;
  params.gain = 1.0f;
  Expected<VoiceId, AudioError> voice = engine->play(dc, params);
  ASSERT_TRUE(voice.has_value());

  engine->setVoiceGain(*voice, 0.4f);
  engine->setVoicePan(*voice, -1.0f);
  Expected<std::vector<float>, AudioError> buf1 = engine->renderSeconds(0.02);
  ASSERT_TRUE(buf1.has_value());
  const AudioMetrics m1 = MeasureAudio(*buf1, kSampleRate);
  EXPECT_THAT(m1.leftPeak, FloatNear(0.4f, 1e-4f));
  EXPECT_THAT(m1.rightPeak, FloatNear(0.0f, 1e-6f));

  engine->setMasterVolume(0.5f);
  Expected<std::vector<float>, AudioError> buf2 = engine->renderSeconds(0.02);
  ASSERT_TRUE(buf2.has_value());
  EXPECT_THAT(MeasureAudio(*buf2, kSampleRate).leftPeak, FloatNear(0.2f, 1e-4f));

  engine->setMasterMuted(true);
  Expected<std::vector<float>, AudioError> buf3 = engine->renderSeconds(0.02);
  ASSERT_TRUE(buf3.has_value());
  EXPECT_FALSE(MeasureAudio(*buf3, kSampleRate).hasSignal);
  EXPECT_TRUE(engine->isPlaying(*voice));

  engine->setMasterMuted(false);
  engine->stopGroup(AudioGroup::Effects, 0.05f);
  Expected<std::vector<float>, AudioError> buf4 = engine->renderSeconds(0.06);
  ASSERT_TRUE(buf4.has_value());
  EXPECT_FALSE(engine->isPlaying(*voice));
}

}  // namespace

}  // namespace donner::engine
