#include "donner/engine/audio/AudioEngine.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <memory>
#include <set>
#include <span>
#include <vector>

#include "donner/base/tests/Runfiles.h"
#include "donner/base/tests/TestTempDir.h"
#include "donner/engine/audio/AudioDecoder.h"
#include "donner/engine/audio/AudioEventScript.h"
#include "donner/engine/audio/RandomSoundPicker.h"
#include "donner/engine/audio/WavWriter.h"
#include "donner/engine/audio/WebAudioOutput.h"

namespace donner::engine {

namespace {

using testing::DoubleNear;
using testing::Eq;
using testing::FloatNear;
using testing::Gt;
using testing::Ne;

TEST(AudioEngineTests, HandleLifecycleAndSafeUnloadRetirement) {
  AudioEngineConfig config;
  config.output.type = AudioOutputType::Null;
  config.output.sampleRateHz = 48000;
  config.loadLimits.maxLoadedSounds = 2;

  Expected<std::unique_ptr<AudioEngine>, AudioError> engine = AudioEngine::Create(config);
  ASSERT_TRUE(engine.has_value());

  std::vector<float> samples(4800, 0.5f);
  Expected<SoundId, AudioError> s1 = (*engine)->loadPcm(samples, 1, 48000);
  Expected<SoundId, AudioError> s2 = (*engine)->loadPcm(samples, 1, 48000);
  ASSERT_TRUE(s1.has_value());
  ASSERT_TRUE(s2.has_value());
  EXPECT_THAT((*engine)->loadedSoundCount(), Eq(2u));

  // Exceeding maxLoadedSounds fails cleanly.
  Expected<SoundId, AudioError> s3 = (*engine)->loadPcm(samples, 1, 48000);
  ASSERT_FALSE(s3.has_value());
  EXPECT_THAT(s3.error().code, Eq(AudioErrorCode::LimitExceeded));

  // Start a voice, then unload the sound: voice stops immediately and stale handle is rejected.
  Expected<VoiceId, AudioError> v1 = (*engine)->play(*s1);
  ASSERT_TRUE(v1.has_value());
  EXPECT_TRUE((*engine)->isPlaying(*v1));

  EXPECT_TRUE((*engine)->unload(*s1));
  EXPECT_FALSE((*engine)->isPlaying(*v1));
  EXPECT_FALSE((*engine)->unload(*s1));
  EXPECT_FALSE((*engine)->soundInfo(*s1).has_value());
  EXPECT_THAT((*engine)->play(*s1).error().code, Eq(AudioErrorCode::SoundNotFound));

  // Reloading reuses the slot with a distinct generation handle.
  Expected<SoundId, AudioError> s1Reload = (*engine)->loadPcm(samples, 1, 48000);
  ASSERT_TRUE(s1Reload.has_value());
  EXPECT_THAT(*s1Reload, Ne(*s1));
  EXPECT_TRUE((*engine)->soundInfo(*s1Reload).has_value());
}

TEST(AudioEngineTests, RandomSoundPickerAvoidsConsecutiveRepeatsAndCoversBag) {
  RandomSoundPicker emptyPicker({}, 1);
  EXPECT_FALSE(emptyPicker.pick().isValid());

  const std::vector<SoundId> single = {SoundId{1}};
  RandomSoundPicker singlePicker(single, 7);
  EXPECT_THAT(singlePicker.pick(), Eq(SoundId{1}));
  EXPECT_THAT(singlePicker.pick(), Eq(SoundId{1}));

  const std::vector<SoundId> pair = {SoundId{10}, SoundId{20}};
  RandomSoundPicker pairPicker(pair, 42);
  SoundId prev = SoundId::Invalid();
  for (int i = 0; i < 40; ++i) {
    const SoundId next = pairPicker.pick();
    EXPECT_THAT(next, Ne(prev));
    prev = next;
  }

  const std::vector<SoundId> five = {SoundId{1}, SoundId{2}, SoundId{3}, SoundId{4}, SoundId{5}};
  RandomSoundPicker pickerA(five, 12345);
  RandomSoundPicker pickerB(five, 12345);
  prev = SoundId::Invalid();
  for (int cycle = 0; cycle < 40; ++cycle) {
    std::set<uint64_t> seenInCycle;
    for (int i = 0; i < 5; ++i) {
      const SoundId a = pickerA.pick();
      const SoundId b = pickerB.pick();
      EXPECT_THAT(a, Eq(b));
      EXPECT_THAT(a, Ne(prev));
      seenInCycle.insert(a.raw);
      prev = a;
    }
    EXPECT_THAT(seenInCycle.size(), Eq(5u));
  }
}

TEST(AudioEngineTests, WebAudioOutputUnlocksAfterFirstUserGesture) {
  AudioOutputConfig outConfig;
  outConfig.type = AudioOutputType::WebAudio;
  outConfig.sampleRateHz = 48000;
  auto webOutput = std::make_unique<WebAudioOutput>(outConfig, /*simulateForTests=*/true);
  WebAudioOutput* rawWebOutput = webOutput.get();

  Expected<std::unique_ptr<AudioEngine>, AudioError> engine =
      AudioEngine::CreateWithOutput(std::move(webOutput));
  ASSERT_TRUE(engine.has_value()) << engine.error();

  EXPECT_THAT(rawWebOutput->unlockState(), Eq(WebAudioUnlockState::Locked));
  EXPECT_FALSE((*engine)->isOutputUnlocked());

  std::vector<float> constant(4800, 0.7f);
  Expected<SoundId, AudioError> sound = (*engine)->loadPcm(constant, 1, 48000);
  ASSERT_TRUE(sound.has_value());
  PlayParams loopParams;
  loopParams.loop = true;
  ASSERT_TRUE((*engine)->play(*sound, loopParams).has_value());

  // Before the first user gesture, output must remain completely silent.
  Expected<std::vector<float>, AudioError> lockedBuf = (*engine)->renderSeconds(0.05);
  ASSERT_TRUE(lockedBuf.has_value());
  EXPECT_FALSE(MeasureAudio(*lockedBuf, 48000).hasSignal);

  // First user gesture unlocks Web Audio and immediately delivers mixed audio.
  (*engine)->notifyUserGesture();
  EXPECT_THAT(rawWebOutput->unlockState(), Eq(WebAudioUnlockState::Unlocked));
  EXPECT_TRUE((*engine)->isOutputUnlocked());

  Expected<std::vector<float>, AudioError> unlockedBuf = (*engine)->renderSeconds(0.05);
  ASSERT_TRUE(unlockedBuf.has_value());
  EXPECT_THAT(MeasureAudio(*unlockedBuf, 48000).peak, FloatNear(0.7f, 1e-4f));
}

TEST(AudioEngineTests, EventScriptRendersTimelineAndWritesDecodableWav) {
  const std::string wavFixture = Runfiles::instance().Rlocation(
      "donner/engine/audio/tests/audio_decoder_corpus/tone_440hz.wav");
  const std::string script =
      "sample_rate 48000\n"
      "duration 0.40\n"
      "load fixture " +
      wavFixture +
      "\n"
      "tone beep 880 0.10 0.6\n"
      "play 0.05 fixture gain=1.0 pan=-1.0\n"
      "play 0.20 beep gain=0.5 pan=1.0 voice=v_beep\n"
      "stop 0.28 v_beep fade_out=0.02\n";

  Expected<RenderedAudioScript, AudioError> rendered = RenderAudioEventScript(script);
  ASSERT_TRUE(rendered.has_value()) << rendered.error();
  EXPECT_THAT(rendered->sampleRateHz, Eq(48000u));
  EXPECT_THAT(rendered->samples.size(), Eq(static_cast<size_t>(48000 * 0.40) * 2u));

  // First 0.05s is silent, then left-panned fixture starts at 0.05s.
  const std::span<const float> firstHalf(rendered->samples.data(),
                                         static_cast<size_t>(48000 * 0.15) * 2u);
  const AudioMetrics m1 = MeasureAudio(firstHalf, 48000);
  EXPECT_THAT(m1.startTimeSeconds, DoubleNear(0.05, 0.002));
  EXPECT_THAT(m1.leftPeak, Gt(0.4f));
  EXPECT_THAT(m1.rightPeak, FloatNear(0.0f, 1e-5f));

  // Second half contains right-panned beep at 0.20s with gain 0.5 * amp 0.6 = 0.3.
  const std::span<const float> secondHalf(
      rendered->samples.data() + static_cast<size_t>(48000 * 0.15) * 2u,
      rendered->samples.size() - static_cast<size_t>(48000 * 0.15) * 2u);
  const AudioMetrics m2 = MeasureAudio(secondHalf, 48000);
  EXPECT_THAT(m2.startTimeSeconds, DoubleNear(0.05, 0.002));
  EXPECT_THAT(m2.leftPeak, FloatNear(0.0f, 1e-5f));
  EXPECT_THAT(m2.rightPeak, FloatNear(0.3f, 0.01f));

  // Round-trip through WriteWavFile -> DecodeAudioFile.
  const std::filesystem::path outWav = TestTempDir() / "donner_audio_render_script.wav";
  ASSERT_TRUE(WriteWavFile(outWav, rendered->samples, 2, rendered->sampleRateHz).has_value());
  Expected<DecodedSound, AudioError> reloaded = DecodeAudioFile(outWav);
  ASSERT_TRUE(reloaded.has_value()) << reloaded.error();
  EXPECT_THAT(reloaded->channels, Eq(2u));
  EXPECT_THAT(reloaded->frameCount(), Eq(19200u));
}

TEST(AudioEngineTests, EventScriptRejectsMalformedCommands) {
  EXPECT_THAT(RenderAudioEventScript("bogus_cmd 0.0 foo\n").error().code,
              Eq(AudioErrorCode::ScriptParseError));
  EXPECT_THAT(RenderAudioEventScript("play 0.0 missing_alias\n").error().code,
              Eq(AudioErrorCode::SoundNotFound));
}

TEST(AudioEngineTests, PlayRandomPlaysWithoutConsecutiveRepetition) {
  AudioEngineConfig config;
  config.output.type = AudioOutputType::Null;
  config.output.sampleRateHz = 48000;
  Expected<std::unique_ptr<AudioEngine>, AudioError> engine = AudioEngine::Create(config);
  ASSERT_TRUE(engine.has_value());

  std::vector<float> a(2400, 0.2f);
  std::vector<float> b(2400, 0.6f);
  std::vector<float> c(2400, 0.9f);
  Expected<SoundId, AudioError> sA = (*engine)->loadPcm(a, 1, 48000);
  Expected<SoundId, AudioError> sB = (*engine)->loadPcm(b, 1, 48000);
  Expected<SoundId, AudioError> sC = (*engine)->loadPcm(c, 1, 48000);
  ASSERT_TRUE(sA.has_value() && sB.has_value() && sC.has_value());

  RandomSoundPicker picker({*sA, *sB, *sC}, /*seed=*/99);
  float prevPeak = -1.0f;
  for (int i = 0; i < 18; ++i) {
    Expected<VoiceId, AudioError> v = (*engine)->playRandom(picker);
    ASSERT_TRUE(v.has_value()) << v.error();
    Expected<std::vector<float>, AudioError> rendered = (*engine)->renderSeconds(0.05);
    ASSERT_TRUE(rendered.has_value());
    const float peak = MeasureAudio(*rendered, 48000).peak;
    EXPECT_THAT(peak, Gt(0.1f));
    EXPECT_THAT(std::fabs(peak - prevPeak), Gt(0.05f));
    prevPeak = peak;
  }
}

}  // namespace

}  // namespace donner::engine
