#include "donner/engine/audio/AudioDecoder.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "donner/base/tests/Runfiles.h"
#include "donner/base/tests/TestTempDir.h"
#include "donner/engine/audio/AudioTypes.h"
#include "donner/engine/audio/WavWriter.h"

namespace donner::engine {

namespace {

using testing::Eq;
using testing::FloatNear;
using testing::Gt;

constexpr double kTwoPi = 6.28318530717958647692;

std::vector<float> MakeSineWave(uint32_t sampleRateHz, uint32_t channels, double freqHz,
                                double durationSeconds, float amplitude) {
  const uint64_t frames = static_cast<uint64_t>(std::round(durationSeconds * sampleRateHz));
  std::vector<float> samples(static_cast<size_t>(frames * channels), 0.0f);
  for (uint64_t i = 0; i < frames; ++i) {
    const float value =
        amplitude * static_cast<float>(std::sin(kTwoPi * freqHz * static_cast<double>(i) /
                                                static_cast<double>(sampleRateHz)));
    for (uint32_t ch = 0; ch < channels; ++ch) {
      samples[static_cast<size_t>(i * channels + ch)] = value;
    }
  }
  return samples;
}

TEST(AudioDecoderTests, RoundTripPcm16AndFloat32Wav) {
  const std::vector<float> mono = MakeSineWave(48000, 1, 440.0, 0.05, 0.6f);
  Expected<std::vector<uint8_t>, AudioError> wav16 =
      EncodeWav(mono, 1, 48000, WavSampleFormat::Pcm16);
  ASSERT_TRUE(wav16.has_value()) << wav16.error();
  EXPECT_THAT(DetectAudioFormat(*wav16), Eq(AudioFormatHint::Wav));

  Expected<DecodedSound, AudioError> decoded16 = DecodeAudioMemory(*wav16);
  ASSERT_TRUE(decoded16.has_value()) << decoded16.error();
  EXPECT_THAT(decoded16->channels, Eq(1u));
  EXPECT_THAT(decoded16->sampleRateHz, Eq(48000u));
  EXPECT_THAT(decoded16->frameCount(), Eq(2400u));
  EXPECT_THAT(decoded16->samples[10], FloatNear(mono[10], 1e-3f));

  const std::vector<float> stereo = MakeSineWave(44100, 2, 880.0, 0.05, 0.4f);
  Expected<std::vector<uint8_t>, AudioError> wav32 =
      EncodeWav(stereo, 2, 44100, WavSampleFormat::Float32);
  ASSERT_TRUE(wav32.has_value()) << wav32.error();

  Expected<DecodedSound, AudioError> decoded32 = DecodeAudioMemory(*wav32);
  ASSERT_TRUE(decoded32.has_value()) << decoded32.error();
  EXPECT_THAT(decoded32->channels, Eq(2u));
  EXPECT_THAT(decoded32->sampleRateHz, Eq(44100u));
  EXPECT_THAT(decoded32->frameCount(), Eq(2205u));
  EXPECT_THAT(decoded32->samples[15], FloatNear(stereo[15], 1e-6f));
}

TEST(AudioDecoderTests, DownmixesFourChannelWavToStereo) {
  const std::vector<float> quad = MakeSineWave(48000, 4, 440.0, 0.02, 0.5f);
  Expected<std::vector<uint8_t>, AudioError> wav =
      EncodeWav(quad, 4, 48000, WavSampleFormat::Float32);
  ASSERT_TRUE(wav.has_value()) << wav.error();

  Expected<DecodedSound, AudioError> decoded = DecodeAudioMemory(*wav);
  ASSERT_TRUE(decoded.has_value()) << decoded.error();
  EXPECT_THAT(decoded->channels, Eq(2u));
  EXPECT_THAT(decoded->frameCount(), Eq(960u));
  const AudioMetrics metrics = MeasureAudio(decoded->samples, decoded->sampleRateHz);
  EXPECT_THAT(metrics.peak, FloatNear(0.5f, 1e-3f));
}

TEST(AudioDecoderTests, DecodesFixtureWavMp3AndOggFiles) {
  const std::string wavPath = Runfiles::instance().Rlocation(
      "donner/engine/audio/tests/audio_decoder_corpus/tone_440hz.wav");
  const std::string mp3Path = Runfiles::instance().Rlocation(
      "donner/engine/audio/tests/audio_decoder_corpus/frames_44100.mp3");
  const std::string oggPath = Runfiles::instance().Rlocation(
      "donner/engine/audio/tests/audio_decoder_corpus/clip_48000.ogg");

  Expected<DecodedSound, AudioError> wav = DecodeAudioFile(wavPath);
  ASSERT_TRUE(wav.has_value()) << wav.error();
  EXPECT_THAT(wav->sampleRateHz, Eq(48000u));
  EXPECT_THAT(wav->channels, Eq(1u));
  EXPECT_THAT(wav->frameCount(), Eq(960u));

  Expected<DecodedSound, AudioError> mp3 = DecodeAudioFile(mp3Path);
  ASSERT_TRUE(mp3.has_value()) << mp3.error();
  EXPECT_THAT(mp3->sampleRateHz, Eq(44100u));
  EXPECT_THAT(mp3->channels, Eq(2u));
  EXPECT_THAT(mp3->frameCount(), Gt(0u));

  Expected<DecodedSound, AudioError> ogg = DecodeAudioFile(oggPath);
  ASSERT_TRUE(ogg.has_value()) << ogg.error();
  EXPECT_THAT(ogg->sampleRateHz, Eq(48000u));
  EXPECT_THAT(ogg->channels, Eq(2u));
  EXPECT_THAT(ogg->frameCount(), Gt(0u));
}

TEST(AudioDecoderTests, EnforcesUntrustedInputLimitsAndRejectsCorruptStreams) {
  EXPECT_THAT(DecodeAudioMemory({}).error().code, Eq(AudioErrorCode::EmptyInput));

  const std::vector<uint8_t> garbage = {'N', 'O', 'P', 'E', 1, 2, 3, 4, 5, 6, 7, 8};
  EXPECT_THAT(DecodeAudioMemory(garbage).error().code, Eq(AudioErrorCode::UnsupportedFormat));

  const std::vector<float> tone = MakeSineWave(48000, 2, 440.0, 0.1, 0.5f);
  Expected<std::vector<uint8_t>, AudioError> wav = EncodeWav(tone, 2, 48000);
  ASSERT_TRUE(wav.has_value());

  AudioLoadLimits smallEncoded;
  smallEncoded.maxEncodedBytes = 64;
  EXPECT_THAT(DecodeAudioMemory(*wav, smallEncoded).error().code,
              Eq(AudioErrorCode::LimitExceeded));

  AudioLoadLimits smallFrames;
  smallFrames.maxDecodedFrames = 100;
  EXPECT_THAT(DecodeAudioMemory(*wav, smallFrames).error().code, Eq(AudioErrorCode::LimitExceeded));

  AudioLoadLimits smallBytes;
  smallBytes.maxDecodedBytes = 512;
  EXPECT_THAT(DecodeAudioMemory(*wav, smallBytes).error().code, Eq(AudioErrorCode::LimitExceeded));

  AudioLoadLimits monoOnly;
  monoOnly.maxChannels = 1;
  EXPECT_THAT(DecodeAudioMemory(*wav, monoOnly).error().code, Eq(AudioErrorCode::LimitExceeded));

  AudioLoadLimits narrowRate;
  narrowRate.minSampleRateHz = 8000;
  narrowRate.maxSampleRateHz = 22050;
  EXPECT_THAT(DecodeAudioMemory(*wav, narrowRate).error().code, Eq(AudioErrorCode::LimitExceeded));

  // Enforce frame limit during chunked OGG decode as well.
  const std::string oggPath = Runfiles::instance().Rlocation(
      "donner/engine/audio/tests/audio_decoder_corpus/clip_48000.ogg");
  AudioLoadLimits tinyOggFrames;
  tinyOggFrames.maxDecodedFrames = 64;
  EXPECT_THAT(DecodeAudioFile(oggPath, tinyOggFrames).error().code,
              Eq(AudioErrorCode::LimitExceeded));
}

TEST(AudioDecoderTests, RejectsLyingWavHeaderAndNonFiniteFloatSamples) {
  std::vector<uint8_t> lyingWav(64, 0);
  std::memcpy(lyingWav.data() + 0, "RIFF", 4);
  const uint32_t hugeSize = 0x7FFFFFFFu;
  std::memcpy(lyingWav.data() + 4, &hugeSize, 4);
  std::memcpy(lyingWav.data() + 8, "WAVE", 4);
  std::memcpy(lyingWav.data() + 12, "fmt ", 4);
  const uint32_t fmtSize = 16;
  const uint16_t pcmFmt = 1;
  const uint16_t channels = 2;
  const uint32_t sr = 48000;
  const uint32_t byteRate = sr * 4;
  const uint16_t blockAlign = 4;
  const uint16_t bps = 16;
  std::memcpy(lyingWav.data() + 16, &fmtSize, 4);
  std::memcpy(lyingWav.data() + 20, &pcmFmt, 2);
  std::memcpy(lyingWav.data() + 22, &channels, 2);
  std::memcpy(lyingWav.data() + 24, &sr, 4);
  std::memcpy(lyingWav.data() + 28, &byteRate, 4);
  std::memcpy(lyingWav.data() + 32, &blockAlign, 2);
  std::memcpy(lyingWav.data() + 34, &bps, 2);
  std::memcpy(lyingWav.data() + 36, "data", 4);
  const uint32_t hugeData = 0x70000000u;
  std::memcpy(lyingWav.data() + 40, &hugeData, 4);

  AudioLoadLimits limits;
  limits.maxDecodedFrames = 10000;
  Expected<DecodedSound, AudioError> res = DecodeAudioMemory(lyingWav, limits);
  EXPECT_FALSE(res.has_value());

  // Craft a Float32 WAV containing a NaN sample directly in the data chunk.
  std::vector<float> clean(32, 0.25f);
  Expected<std::vector<uint8_t>, AudioError> f32Wav =
      EncodeWav(clean, 1, 48000, WavSampleFormat::Float32);
  ASSERT_TRUE(f32Wav.has_value());
  const float nanVal = std::numeric_limits<float>::quiet_NaN();
  std::memcpy(f32Wav->data() + 44 + 4, &nanVal, sizeof(float));
  Expected<DecodedSound, AudioError> nanRes = DecodeAudioMemory(*f32Wav);
  ASSERT_FALSE(nanRes.has_value());
  EXPECT_THAT(nanRes.error().code, Eq(AudioErrorCode::DecodeFailed));
}

TEST(AudioDecoderTests, WritesAndReloadsWavFileOnDisk) {
  const std::filesystem::path wavPath = TestTempDir() / "donner_audio_wav_roundtrip.wav";

  const std::vector<float> stereo = MakeSineWave(48000, 2, 440.0, 0.04, 0.75f);
  Expected<void, AudioError> written = WriteWavFile(wavPath, stereo, 2, 48000);
  ASSERT_TRUE(written.has_value()) << written.error();

  Expected<DecodedSound, AudioError> reloaded = DecodeAudioFile(wavPath);
  ASSERT_TRUE(reloaded.has_value()) << reloaded.error();
  EXPECT_THAT(reloaded->frameCount(), Eq(1920u));
  const AudioMetrics metrics = MeasureAudio(reloaded->samples, reloaded->sampleRateHz);
  EXPECT_THAT(metrics.peak, FloatNear(0.75f, 2e-3f));
}

}  // namespace

}  // namespace donner::engine
