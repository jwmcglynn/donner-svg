# donner/engine/audio

Handle-based stereo audio engine for games and offline rendering with zero audio-thread allocations.

## Features

- Bounded decoding for WAV, MP3, and OGG Vorbis (via vendored `miniaudio` and `stb_vorbis`) with configurable byte, frame, channel, sample-rate, and sound-count limits.
- Real-time stereo mixer (`AudioMixer`) driven by a lock-free SPSC command queue: no heap allocations or mutexes on the audio thread.
- Voice playback with priority, gain, stereo pan, pitch resampling, looping, start offset, and fade-in/fade-out.
- Music playback with sample-accurate intro-to-loop chaining, crossfades, and stop-with-fade.
- Mixing groups (`Music`, `Effects`, `Voice`) with independent volume, mute, pause, and per-group voice limits with priority stealing.
- Deterministic non-repeating random sound selection (`RandomSoundPicker`).
- Three output backends: `MiniaudioOutput` (native), `WebAudioOutput` (browser with first-user-gesture unlock), and `NullAudioOutput` (deterministic in-memory rendering).
- Offline CLI tool `//donner/engine/audio:audio_render` to render an event list to a WAV file.

## Example

```cpp
#include "donner/engine/audio/AudioEngine.h"
#include "donner/engine/audio/RandomSoundPicker.h"

using namespace donner::engine;

AudioEngineConfig config;
config.output.type = AudioOutputType::Null;  // Or Miniaudio / WebAudio
config.output.sampleRateHz = 48000;

auto engine = AudioEngine::Create(config);
if (!engine) {
  return;
}

auto intro = (*engine)->loadFromFile("music_intro.ogg");
auto loop = (*engine)->loadFromFile("music_loop.ogg");
auto hitA = (*engine)->loadFromFile("hit_a.wav");
auto hitB = (*engine)->loadFromFile("hit_b.wav");

MusicParams music;
music.intro = *intro;
music.loop = *loop;
music.gain = 0.6f;
(*engine)->playMusic(music);

RandomSoundPicker picker({*hitA, *hitB}, /*seed=*/42);
PlayParams sfx;
sfx.group = AudioGroup::Effects;
sfx.priority = 160;
sfx.pan = -0.25f;
sfx.pitch = 1.05f;
(*engine)->playRandom(picker, sfx);

// For Null output, render mixed stereo PCM directly into memory:
auto pcm = (*engine)->renderSeconds(1.0);
```

## Offline Renderer (`audio_render`)

```sh
# script.txt:
#   sample_rate 48000
#   duration 1.0
#   tone beep 440 0.25 0.5
#   play 0.1 beep group=effects gain=0.8 pan=-0.5
bazel run //donner/engine/audio:audio_render -- --events script.txt --output out.wav
```
