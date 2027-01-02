#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <vector>

#include "donner/engine/audio/AudioMixer.h"

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
    __has_feature(memory_sanitizer)
#define DONNER_AUDIO_HAS_SANITIZER 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define DONNER_AUDIO_HAS_SANITIZER 1
#endif

namespace {

thread_local bool gTrackAudioThreadAllocations = false;
thread_local uint64_t gAudioThreadAllocations = 0;

}  // namespace

#if !defined(DONNER_AUDIO_HAS_SANITIZER)
void* operator new(std::size_t size) {
  if (gTrackAudioThreadAllocations) {
    ++gAudioThreadAllocations;
  }
  void* ptr = std::malloc(size == 0 ? 1 : size);
  if (ptr == nullptr) {
    std::abort();
  }
  return ptr;
}

void* operator new[](std::size_t size) {
  return ::operator new(size);
}

void operator delete(void* ptr) noexcept {
  std::free(ptr);
}

void operator delete[](void* ptr) noexcept {
  std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
  std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
  std::free(ptr);
}
#endif

namespace donner::engine {

namespace {

using testing::Eq;
using testing::Gt;

TEST(AudioNoAllocTests, MixerRenderFramesPerformsZeroHeapAllocations) {
  AudioMixer mixer(48000);

  DecodedSound soundA;
  soundA.channels = 1;
  soundA.sampleRateHz = 48000;
  soundA.samples.assign(4800, 0.5f);

  DecodedSound soundB;
  soundB.channels = 2;
  soundB.sampleRateHz = 44100;
  soundB.samples.assign(4410 * 2, 0.25f);

  std::vector<float> outputBuffer(512 * 2, 0.0f);

  gAudioThreadAllocations = 0;
  gTrackAudioThreadAllocations = true;

  for (uint32_t i = 0; i < 40; ++i) {
    AudioCommand start;
    start.type = AudioCommandType::StartVoice;
    start.voiceId = VoiceId{i + 1u};
    start.group = (i % 3u == 0u) ? AudioGroup::Music : AudioGroup::Effects;
    start.priority = static_cast<uint8_t>((i * 17u) % 256u);
    start.value = 0.5f;
    start.pan = (i % 2u == 0u) ? -0.5f : 0.5f;
    start.pitch = 1.0f + 0.02f * static_cast<float>(i % 5u);
    start.fadeSeconds = 0.01f;
    start.sound = &soundA;
    start.chainedLoopSound = &soundB;
    ASSERT_TRUE(mixer.enqueueCommand(start));
  }

  for (int block = 0; block < 20; ++block) {
    if (block == 5) {
      AudioCommand stop;
      stop.type = AudioCommandType::StopVoice;
      stop.voiceId = VoiceId{1};
      stop.fadeSeconds = 0.02f;
      ASSERT_TRUE(mixer.enqueueCommand(stop));
    }
    if (block == 10) {
      AudioCommand unload;
      unload.type = AudioCommandType::UnloadSound;
      unload.sound = &soundA;
      unload.epoch = 1;
      ASSERT_TRUE(mixer.enqueueCommand(unload));
    }
    mixer.renderFrames(outputBuffer);
  }

  gTrackAudioThreadAllocations = false;

  EXPECT_THAT(gAudioThreadAllocations, Eq(0u));
  EXPECT_THAT(mixer.processedEpoch(), Eq(1u));
  EXPECT_THAT(mixer.totalFramesRendered(), Gt(0u));
}

}  // namespace

}  // namespace donner::engine
