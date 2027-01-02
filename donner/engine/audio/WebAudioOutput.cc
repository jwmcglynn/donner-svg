#include "donner/engine/audio/WebAudioOutput.h"

#include <algorithm>

#include "donner/engine/audio/AudioMixer.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace donner::engine {

std::ostream& operator<<(std::ostream& os, WebAudioUnlockState state) {
  switch (state) {
    case WebAudioUnlockState::Uninitialized: return os << "Uninitialized";
    case WebAudioUnlockState::Locked: return os << "Locked";
    case WebAudioUnlockState::Unlocked: return os << "Unlocked";
  }
  return os << "Unknown";
}

#if defined(__EMSCRIPTEN__)

extern "C" {

EMSCRIPTEN_KEEPALIVE void DonnerEngineWebAudioRender(void* userData, uint32_t frameCount) {
  if (userData != nullptr) {
    static_cast<WebAudioOutput*>(userData)->renderBridgeFrames(frameCount);
  }
}

EMSCRIPTEN_KEEPALIVE void DonnerEngineWebAudioUnlocked(void* userData) {
  if (userData != nullptr) {
    static_cast<WebAudioOutput*>(userData)->markUnlockedFromBridge();
  }
}

}  // extern "C"

EM_JS(int, DonnerWebAudioStartJs,
      (void* handle, uint32_t sampleRateHz, uint32_t bufferFrames, float* scratchPtr), {
        const AudioCtx = window.AudioContext || window.webkitAudioContext;
        if (!AudioCtx) {
          return 0;
        }
        window.__donnerAudioContexts = window.__donnerAudioContexts || new Map();
        const ctx = new AudioCtx({sampleRate : sampleRateHz});
        const node = ctx.createScriptProcessor(bufferFrames, 0, 2);
        const state = {ctx, node, scratchPtr, bufferFrames, listeners : []};

        node.onaudioprocess = function(event) {
          const outL = event.outputBuffer.getChannelData(0);
          const outR = event.outputBuffer.getChannelData(1);
          const frames = Math.min(outL.length, state.bufferFrames);
          _DonnerEngineWebAudioRender(handle, frames);
          const base = state.scratchPtr >> 2;
          for (let i = 0; i < frames; ++i) {
            outL[i] = HEAPF32[base + i * 2];
            outR[i] = HEAPF32[base + i * 2 + 1];
          }
          for (let i = frames; i < outL.length; ++i) {
            outL[i] = 0.0;
            outR[i] = 0.0;
          }
        };
        node.connect(ctx.destination);

        const tryUnlock = function() {
          if (ctx.state == = 'running') {
            _DonnerEngineWebAudioUnlocked(handle);
            return;
          }
          ctx.resume()
              .then(function() {
                if (ctx.state == = 'running') {
                  _DonnerEngineWebAudioUnlocked(handle);
                }
              })
              .catch(function(){});
        };

        const events = [ 'pointerdown', 'keydown', 'touchstart', 'mousedown' ];
        for (const evt of events) {
          window.addEventListener(evt, tryUnlock, {capture : true, passive : true});
          state.listeners.push([ evt, tryUnlock ]);
        }
        if (ctx.state == = 'running') {
          _DonnerEngineWebAudioUnlocked(handle);
        }

        window.__donnerAudioContexts.set(handle, state);
        return 1;
      });

EM_JS(void, DonnerWebAudioResumeJs, (void* handle), {
  const map = window.__donnerAudioContexts;
  const state = map ? map.get(handle) : null;
  if (!state) {
    return;
  }
  state.ctx.resume()
      .then(function() {
        if (state.ctx.state == = 'running') {
          _DonnerEngineWebAudioUnlocked(handle);
        }
      })
      .catch(function(){});
});

EM_JS(void, DonnerWebAudioStopJs, (void* handle), {
  const map = window.__donnerAudioContexts;
  const state = map ? map.get(handle) : null;
  if (!state) {
    return;
  }
  for (const[evt, fn] of state.listeners) {
    window.removeEventListener(evt, fn, {capture : true});
  }
  try {
    state.node.disconnect();
    state.ctx.close();
  } catch (e) {}
  map.delete(handle);
});

#endif

WebAudioOutput::WebAudioOutput(const AudioOutputConfig& config, bool simulateForTests)
    : sampleRateHz_(config.sampleRateHz > 0 ? config.sampleRateHz : 48000),
      bufferFrames_(config.bufferFrames > 0 ? config.bufferFrames : 512),
      simulateForTests_(simulateForTests) {}

WebAudioOutput::~WebAudioOutput() {
  stop();
}

Expected<void, AudioError> WebAudioOutput::start(AudioMixer& mixer) {
  if (running_) {
    return {};
  }

  mixer_ = &mixer;
  scratchBuffer_.assign(static_cast<size_t>(bufferFrames_) * 2u, 0.0f);

#if defined(__EMSCRIPTEN__)
  unlockState_.store(WebAudioUnlockState::Locked, std::memory_order_release);
  if (DonnerWebAudioStartJs(this, sampleRateHz_, bufferFrames_, scratchBuffer_.data()) == 0) {
    mixer_ = nullptr;
    unlockState_.store(WebAudioUnlockState::Uninitialized, std::memory_order_release);
    return Unexpected(
        AudioError{AudioErrorCode::DeviceInitFailed, "Browser Web Audio API is unavailable"});
  }
  running_ = true;
  return {};
#else
  if (!simulateForTests_) {
    mixer_ = nullptr;
    return Unexpected(AudioError{AudioErrorCode::OutputUnavailable,
                                 "WebAudioOutput requires an Emscripten browser runtime"});
  }
  unlockState_.store(WebAudioUnlockState::Locked, std::memory_order_release);
  running_ = true;
  return {};
#endif
}

void WebAudioOutput::stop() {
  if (!running_) {
    return;
  }
#if defined(__EMSCRIPTEN__)
  DonnerWebAudioStopJs(this);
#endif
  running_ = false;
  mixer_ = nullptr;
  unlockState_.store(WebAudioUnlockState::Uninitialized, std::memory_order_release);
}

void WebAudioOutput::notifyUserGesture() noexcept {
  if (!running_) {
    return;
  }
#if defined(__EMSCRIPTEN__)
  DonnerWebAudioResumeJs(this);
#endif
  if (unlockState_.load(std::memory_order_acquire) == WebAudioUnlockState::Locked) {
    unlockState_.store(WebAudioUnlockState::Unlocked, std::memory_order_release);
  }
}

Expected<void, AudioError> WebAudioOutput::renderFrames(std::span<float> interleavedStereo) {
  if (!simulateForTests_) {
    return Unexpected(AudioError{AudioErrorCode::OutputUnavailable,
                                 "renderFrames is only supported in simulated WebAudio test mode"});
  }
  if (!running_ || mixer_ == nullptr) {
    return Unexpected(
        AudioError{AudioErrorCode::OutputUnavailable, "WebAudioOutput is not started"});
  }
  if (interleavedStereo.size() % 2u != 0u) {
    return Unexpected(AudioError{AudioErrorCode::InvalidArgument,
                                 "Interleaved stereo buffer length must be even"});
  }
  if (!isUnlocked()) {
    // INVARIANT: Keep Web Audio silent before the first user gesture unlocks playback.
    std::fill(interleavedStereo.begin(), interleavedStereo.end(), 0.0f);
    return {};
  }
  mixer_->renderFrames(interleavedStereo);
  return {};
}

void WebAudioOutput::renderBridgeFrames(uint32_t frameCount) noexcept {
  if (mixer_ == nullptr) {
    return;
  }
  const size_t clampedFrames =
      std::min(static_cast<size_t>(frameCount), scratchBuffer_.size() / 2u);
  const std::span<float> out(scratchBuffer_.data(), clampedFrames * 2u);
  if (!isUnlocked()) {
    std::fill(out.begin(), out.end(), 0.0f);
    return;
  }
  mixer_->renderFrames(out);
}

void WebAudioOutput::markUnlockedFromBridge() noexcept {
  unlockState_.store(WebAudioUnlockState::Unlocked, std::memory_order_release);
}

}  // namespace donner::engine
