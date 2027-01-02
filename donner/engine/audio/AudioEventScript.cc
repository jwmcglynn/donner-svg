#include "donner/engine/audio/AudioEventScript.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <utility>

#include "donner/engine/audio/AudioEngine.h"

namespace donner::engine {

namespace {

constexpr size_t kMaxScriptBytes = 1024u * 1024u;
constexpr size_t kMaxScriptLines = 10000u;
constexpr double kMaxRenderDurationSeconds = 600.0;
constexpr double kTwoPi = 6.28318530717958647692;

enum class ScriptEventKind : uint8_t {
  Play,
  Stop,
  Music,
  StopMusic,
  GroupVolume,
  GroupMute,
  GroupPause,
  GroupLimit,
};

struct AssetDecl {
  std::string alias;
  bool isTone = false;
  std::string path;
  double toneFreqHz = 440.0;
  double toneDurationSeconds = 0.1;
  float toneAmplitude = 0.5f;
};

struct ScriptEvent {
  size_t order = 0;
  double timeSeconds = 0.0;
  ScriptEventKind kind = ScriptEventKind::Play;
  std::string primaryAlias;
  std::string secondaryAlias;
  std::string voiceAlias;
  PlayParams playParams;
  MusicParams musicParams;
  AudioGroup group = AudioGroup::Effects;
  float scalarValue = 0.0f;
  bool boolValue = false;
  uint32_t uintValue = 0;
};

struct ParsedScript {
  uint32_t sampleRateHz = 48000;
  double durationSeconds = -1.0;
  std::vector<AssetDecl> assets;
  std::vector<ScriptEvent> events;
};

AudioError MakeScriptError(size_t lineNumber, const std::string& detail) {
  return AudioError{AudioErrorCode::ScriptParseError,
                    "Line " + std::to_string(lineNumber) + ": " + detail};
}

std::vector<std::string> TokenizeLine(std::string_view line) {
  const size_t hashPos = line.find('#');
  if (hashPos != std::string_view::npos) {
    line = line.substr(0, hashPos);
  }
  std::vector<std::string> tokens;
  std::istringstream iss{std::string(line)};
  std::string token;
  while (iss >> token) {
    tokens.push_back(std::move(token));
  }
  return tokens;
}

bool ParseDouble(const std::string& text, double& out) {
  if (text.empty()) {
    return false;
  }
  char* endPtr = nullptr;
  out = std::strtod(text.c_str(), &endPtr);
  return endPtr != text.c_str() && *endPtr == '\0' && std::isfinite(out);
}

bool ParseUint32(const std::string& text, uint32_t& out) {
  if (text.empty()) {
    return false;
  }
  uint32_t value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
    return false;
  }
  out = value;
  return true;
}

bool ParseBoolToken(const std::string& text, bool& out) {
  if (text == "1" || text == "true") {
    out = true;
    return true;
  }
  if (text == "0" || text == "false") {
    out = false;
    return true;
  }
  return false;
}

bool ParseGroupToken(const std::string& text, AudioGroup& out) {
  if (text == "music") {
    out = AudioGroup::Music;
    return true;
  }
  if (text == "effects") {
    out = AudioGroup::Effects;
    return true;
  }
  if (text == "voice") {
    out = AudioGroup::Voice;
    return true;
  }
  return false;
}

bool SplitKeyValue(const std::string& token, std::string& key, std::string& val) {
  const size_t eq = token.find('=');
  if (eq == std::string::npos || eq == 0 || eq + 1 >= token.size()) {
    return false;
  }
  key = token.substr(0, eq);
  val = token.substr(eq + 1);
  return true;
}

bool ApplyNumericPlayOption(const std::string& key, double num, PlayParams& params) {
  if (key == "gain") {
    params.gain = static_cast<float>(num);
    return true;
  }
  if (key == "pan") {
    params.pan = static_cast<float>(num);
    return true;
  }
  if (key == "pitch") {
    params.pitch = static_cast<float>(num);
    return true;
  }
  if (key == "offset") {
    params.startOffsetSeconds = num;
    return true;
  }
  if (key == "fade_in") {
    params.fadeInSeconds = static_cast<float>(num);
    return true;
  }
  return false;
}

bool ApplyNonNumericPlayOption(const std::string& key, const std::string& val, ScriptEvent& event) {
  if (key == "group") {
    return ParseGroupToken(val, event.playParams.group);
  }
  if (key == "voice") {
    event.voiceAlias = val;
    return true;
  }
  if (key == "loop") {
    return ParseBoolToken(val, event.playParams.loop);
  }
  if (key == "priority") {
    uint32_t uval = 0;
    if (!ParseUint32(val, uval) || uval > 255u) {
      return false;
    }
    event.playParams.priority = static_cast<uint8_t>(uval);
    return true;
  }
  return false;
}

Expected<void, AudioError> ParsePlayOption(const std::string& token, size_t lineNumber,
                                           ScriptEvent& event) {
  std::string key;
  std::string val;
  if (!SplitKeyValue(token, key, val)) {
    return Unexpected(MakeScriptError(lineNumber, "Expected key=value option: " + token));
  }
  if (ApplyNonNumericPlayOption(key, val, event)) {
    return {};
  }
  double num = 0.0;
  if (ParseDouble(val, num) && ApplyNumericPlayOption(key, num, event.playParams)) {
    return {};
  }
  return Unexpected(MakeScriptError(lineNumber, "Invalid play option: " + token));
}

Expected<void, AudioError> ParseMusicOption(const std::string& token, size_t lineNumber,
                                            MusicParams& params) {
  std::string key;
  std::string val;
  double num = 0.0;
  if (!SplitKeyValue(token, key, val) || !ParseDouble(val, num)) {
    return Unexpected(MakeScriptError(lineNumber, "Invalid music option: " + token));
  }
  if (key == "gain") {
    params.gain = static_cast<float>(num);
    return {};
  }
  if (key == "pitch") {
    params.pitch = static_cast<float>(num);
    return {};
  }
  if (key == "fade_in") {
    params.fadeInSeconds = static_cast<float>(num);
    return {};
  }
  if (key == "crossfade") {
    params.crossFadeSeconds = static_cast<float>(num);
    return {};
  }
  return Unexpected(MakeScriptError(lineNumber, "Unknown music option: " + key));
}

Expected<void, AudioError> ParseToneDirective(const std::vector<std::string>& tokens,
                                              size_t lineNumber, ParsedScript& script) {
  if (tokens.size() < 4 || tokens.size() > 5) {
    return Unexpected(
        MakeScriptError(lineNumber, "tone requires <alias> <freq_hz> <duration_s> [amp]"));
  }
  double freq = 0.0;
  double dur = 0.0;
  double amp = 0.5;
  if (!ParseDouble(tokens[2], freq) || !ParseDouble(tokens[3], dur) || freq <= 0.0 || dur <= 0.0) {
    return Unexpected(MakeScriptError(lineNumber, "Invalid tone frequency or duration"));
  }
  if (tokens.size() == 5 && (!ParseDouble(tokens[4], amp) || amp < 0.0)) {
    return Unexpected(MakeScriptError(lineNumber, "Invalid tone amplitude"));
  }
  AssetDecl decl;
  decl.alias = tokens[1];
  decl.isTone = true;
  decl.toneFreqHz = freq;
  decl.toneDurationSeconds = dur;
  decl.toneAmplitude = static_cast<float>(amp);
  script.assets.push_back(std::move(decl));
  return {};
}

Expected<void, AudioError> ParseLoadDirective(const std::vector<std::string>& tokens,
                                              size_t lineNumber, ParsedScript& script) {
  if (tokens.size() != 3) {
    return Unexpected(MakeScriptError(lineNumber, "load requires <alias> <path>"));
  }
  AssetDecl decl;
  decl.alias = tokens[1];
  decl.path = tokens[2];
  script.assets.push_back(std::move(decl));
  return {};
}

Expected<float, AudioError> ParseFadeArg(const std::string& arg, size_t lineNumber) {
  const std::string raw = arg.rfind("fade_out=", 0) == 0 ? arg.substr(9) : arg;
  double fade = 0.0;
  if (!ParseDouble(raw, fade) || fade < 0.0) {
    return Unexpected(MakeScriptError(lineNumber, "Invalid fade_out value: " + arg));
  }
  return static_cast<float>(fade);
}

Expected<void, AudioError> ParsePlayEvent(const std::vector<std::string>& tokens, size_t lineNumber,
                                          double timeSeconds, ParsedScript& script) {
  if (tokens.size() < 3) {
    return Unexpected(MakeScriptError(lineNumber, "play requires <time_s> <alias>"));
  }
  ScriptEvent event;
  event.order = script.events.size();
  event.timeSeconds = timeSeconds;
  event.kind = ScriptEventKind::Play;
  event.primaryAlias = tokens[2];
  for (size_t i = 3; i < tokens.size(); ++i) {
    if (Expected<void, AudioError> opt = ParsePlayOption(tokens[i], lineNumber, event);
        !opt.has_value()) {
      return opt;
    }
  }
  script.events.push_back(std::move(event));
  return {};
}

Expected<void, AudioError> ParseStopEvent(const std::vector<std::string>& tokens, size_t lineNumber,
                                          double timeSeconds, ParsedScript& script) {
  if (tokens.size() < 3 || tokens.size() > 4) {
    return Unexpected(
        MakeScriptError(lineNumber, "stop requires <time_s> <voice_alias> [fade_out=s]"));
  }
  ScriptEvent event;
  event.order = script.events.size();
  event.timeSeconds = timeSeconds;
  event.kind = ScriptEventKind::Stop;
  event.voiceAlias = tokens[2];
  if (tokens.size() == 4) {
    Expected<float, AudioError> fade = ParseFadeArg(tokens[3], lineNumber);
    if (!fade.has_value()) {
      return Unexpected(std::move(fade).error());
    }
    event.scalarValue = *fade;
  }
  script.events.push_back(std::move(event));
  return {};
}

Expected<void, AudioError> ParseMusicEvent(const std::vector<std::string>& tokens,
                                           size_t lineNumber, double timeSeconds,
                                           ParsedScript& script) {
  if (tokens.size() < 4) {
    return Unexpected(
        MakeScriptError(lineNumber, "music requires <time_s> <intro|none> <loop|none>"));
  }
  ScriptEvent event;
  event.order = script.events.size();
  event.timeSeconds = timeSeconds;
  event.kind = ScriptEventKind::Music;
  event.primaryAlias = tokens[2];
  event.secondaryAlias = tokens[3];
  for (size_t i = 4; i < tokens.size(); ++i) {
    if (Expected<void, AudioError> opt = ParseMusicOption(tokens[i], lineNumber, event.musicParams);
        !opt.has_value()) {
      return opt;
    }
  }
  script.events.push_back(std::move(event));
  return {};
}

Expected<void, AudioError> ParseStopMusicEvent(const std::vector<std::string>& tokens,
                                               size_t lineNumber, double timeSeconds,
                                               ParsedScript& script) {
  if (tokens.size() > 3) {
    return Unexpected(MakeScriptError(lineNumber, "Too many arguments to stop_music"));
  }
  ScriptEvent event;
  event.order = script.events.size();
  event.timeSeconds = timeSeconds;
  event.kind = ScriptEventKind::StopMusic;
  if (tokens.size() == 3) {
    Expected<float, AudioError> fade = ParseFadeArg(tokens[2], lineNumber);
    if (!fade.has_value()) {
      return Unexpected(std::move(fade).error());
    }
    event.scalarValue = *fade;
  }
  script.events.push_back(std::move(event));
  return {};
}

Expected<void, AudioError> ParseGroupEvent(const std::vector<std::string>& tokens,
                                           size_t lineNumber, double timeSeconds,
                                           ParsedScript& script) {
  if (tokens.size() != 4) {
    return Unexpected(
        MakeScriptError(lineNumber, tokens[0] + " requires <time_s> <group> <value>"));
  }
  ScriptEvent event;
  event.order = script.events.size();
  event.timeSeconds = timeSeconds;
  if (!ParseGroupToken(tokens[2], event.group)) {
    return Unexpected(MakeScriptError(lineNumber, "Unknown group: " + tokens[2]));
  }
  if (tokens[0] == "group_volume") {
    double vol = 0.0;
    if (!ParseDouble(tokens[3], vol) || vol < 0.0) {
      return Unexpected(MakeScriptError(lineNumber, "Invalid group volume"));
    }
    event.kind = ScriptEventKind::GroupVolume;
    event.scalarValue = static_cast<float>(vol);
  } else if (tokens[0] == "group_mute" || tokens[0] == "group_pause") {
    if (!ParseBoolToken(tokens[3], event.boolValue)) {
      return Unexpected(MakeScriptError(lineNumber, "Expected 0/1 or true/false"));
    }
    event.kind =
        (tokens[0] == "group_mute") ? ScriptEventKind::GroupMute : ScriptEventKind::GroupPause;
  } else {
    if (!ParseUint32(tokens[3], event.uintValue)) {
      return Unexpected(MakeScriptError(lineNumber, "Invalid group voice limit"));
    }
    event.kind = ScriptEventKind::GroupLimit;
  }
  script.events.push_back(std::move(event));
  return {};
}

Expected<void, AudioError> ParseSampleRateDirective(const std::vector<std::string>& tokens,
                                                    size_t lineNumber, ParsedScript& script) {
  uint32_t rate = 0;
  if (tokens.size() != 2 || !ParseUint32(tokens[1], rate) || rate < 4000u || rate > 192000u) {
    return Unexpected(MakeScriptError(lineNumber, "Invalid sample_rate directive"));
  }
  script.sampleRateHz = rate;
  return {};
}

Expected<void, AudioError> ParseDurationDirective(const std::vector<std::string>& tokens,
                                                  size_t lineNumber, ParsedScript& script) {
  double dur = 0.0;
  if (tokens.size() != 2 || !ParseDouble(tokens[1], dur) || dur < 0.0 ||
      dur > kMaxRenderDurationSeconds) {
    return Unexpected(MakeScriptError(lineNumber, "Invalid duration directive"));
  }
  script.durationSeconds = dur;
  return {};
}

Expected<void, AudioError> ParseHeaderDirective(const std::vector<std::string>& tokens,
                                                size_t lineNumber, ParsedScript& script) {
  if (tokens[0] == "sample_rate") {
    return ParseSampleRateDirective(tokens, lineNumber, script);
  }
  if (tokens[0] == "duration") {
    return ParseDurationDirective(tokens, lineNumber, script);
  }
  return tokens[0] == "load" ? ParseLoadDirective(tokens, lineNumber, script)
                             : ParseToneDirective(tokens, lineNumber, script);
}

bool IsGroupCommand(const std::string& cmd) {
  return cmd == "group_volume" || cmd == "group_mute" || cmd == "group_pause" ||
         cmd == "group_limit";
}

Expected<void, AudioError> ParseTimedEvent(const std::vector<std::string>& tokens,
                                           size_t lineNumber, ParsedScript& script) {
  double timeSeconds = 0.0;
  if (tokens.size() < 2 || !ParseDouble(tokens[1], timeSeconds) || timeSeconds < 0.0) {
    return Unexpected(MakeScriptError(lineNumber, "Invalid event timestamp"));
  }
  const std::string& cmd = tokens[0];
  if (cmd == "play") {
    return ParsePlayEvent(tokens, lineNumber, timeSeconds, script);
  }
  if (cmd == "stop") {
    return ParseStopEvent(tokens, lineNumber, timeSeconds, script);
  }
  if (cmd == "music") {
    return ParseMusicEvent(tokens, lineNumber, timeSeconds, script);
  }
  if (cmd == "stop_music") {
    return ParseStopMusicEvent(tokens, lineNumber, timeSeconds, script);
  }
  if (IsGroupCommand(cmd)) {
    return ParseGroupEvent(tokens, lineNumber, timeSeconds, script);
  }
  return Unexpected(MakeScriptError(lineNumber, "Unknown command: " + cmd));
}

Expected<void, AudioError> ParseScriptLine(const std::vector<std::string>& tokens,
                                           size_t lineNumber, ParsedScript& script) {
  const std::string& cmd = tokens[0];
  if (cmd == "sample_rate" || cmd == "duration" || cmd == "load" || cmd == "tone") {
    return ParseHeaderDirective(tokens, lineNumber, script);
  }
  return ParseTimedEvent(tokens, lineNumber, script);
}

Expected<ParsedScript, AudioError> ParseScriptText(std::string_view scriptText) {
  if (scriptText.size() > kMaxScriptBytes) {
    return Unexpected(
        AudioError{AudioErrorCode::LimitExceeded, "Event script exceeds 1 MiB size limit"});
  }
  ParsedScript script;
  std::istringstream iss{std::string(scriptText)};
  std::string line;
  size_t lineNumber = 0;
  while (std::getline(iss, line)) {
    ++lineNumber;
    if (lineNumber > kMaxScriptLines) {
      return Unexpected(
          AudioError{AudioErrorCode::LimitExceeded, "Event script exceeds line limit"});
    }
    const std::vector<std::string> tokens = TokenizeLine(line);
    if (tokens.empty()) {
      continue;
    }
    if (Expected<void, AudioError> parsed = ParseScriptLine(tokens, lineNumber, script);
        !parsed.has_value()) {
      return Unexpected(std::move(parsed).error());
    }
  }
  return script;
}

Expected<SoundId, AudioError> LoadToneAsset(AudioEngine& engine, const AssetDecl& decl,
                                            uint32_t sampleRateHz) {
  const uint64_t frames =
      static_cast<uint64_t>(std::max(1.0, std::round(decl.toneDurationSeconds * sampleRateHz)));
  if (frames > static_cast<uint64_t>(sampleRateHz) * 60u) {
    return Unexpected(AudioError{AudioErrorCode::LimitExceeded, "Tone duration exceeds 60s"});
  }
  std::vector<float> samples(static_cast<size_t>(frames), 0.0f);
  for (uint64_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(sampleRateHz);
    samples[static_cast<size_t>(i)] =
        decl.toneAmplitude * static_cast<float>(std::sin(kTwoPi * decl.toneFreqHz * t));
  }
  return engine.loadPcm(samples, 1u, sampleRateHz);
}

Expected<std::map<std::string, SoundId>, AudioError> LoadAllAssets(
    AudioEngine& engine, const std::vector<AssetDecl>& assets, uint32_t sampleRateHz,
    const std::filesystem::path& baseDir) {
  std::map<std::string, SoundId> map;
  for (const AssetDecl& decl : assets) {
    Expected<SoundId, AudioError> loaded =
        decl.isTone ? LoadToneAsset(engine, decl, sampleRateHz)
                    : engine.loadFromFile(baseDir.empty() ? std::filesystem::path(decl.path)
                                                          : baseDir / decl.path);
    if (!loaded.has_value()) {
      return Unexpected(std::move(loaded).error());
    }
    map[decl.alias] = *loaded;
  }
  return map;
}

Expected<void, AudioError> ExecuteMusicEvent(AudioEngine& engine, const ScriptEvent& event,
                                             const std::map<std::string, SoundId>& assets) {
  MusicParams params = event.musicParams;
  if (event.primaryAlias != "none") {
    const auto it = assets.find(event.primaryAlias);
    if (it == assets.end()) {
      return Unexpected(AudioError{AudioErrorCode::SoundNotFound,
                                   "Unknown music intro alias: " + event.primaryAlias});
    }
    params.intro = it->second;
  }
  if (event.secondaryAlias != "none") {
    const auto it = assets.find(event.secondaryAlias);
    if (it == assets.end()) {
      return Unexpected(AudioError{AudioErrorCode::SoundNotFound,
                                   "Unknown music loop alias: " + event.secondaryAlias});
    }
    params.loop = it->second;
  }
  Expected<VoiceId, AudioError> voice = engine.playMusic(params);
  if (!voice.has_value()) {
    return Unexpected(std::move(voice).error());
  }
  return {};
}

Expected<void, AudioError> ExecutePlayEvent(AudioEngine& engine, const ScriptEvent& event,
                                            const std::map<std::string, SoundId>& assets,
                                            std::map<std::string, VoiceId>& voices) {
  const auto it = assets.find(event.primaryAlias);
  if (it == assets.end()) {
    return Unexpected(
        AudioError{AudioErrorCode::SoundNotFound, "Unknown sound alias: " + event.primaryAlias});
  }
  Expected<VoiceId, AudioError> voice = engine.play(it->second, event.playParams);
  if (voice.has_value() && !event.voiceAlias.empty()) {
    voices[event.voiceAlias] = *voice;
  }
  return {};
}

Expected<void, AudioError> ExecuteEvent(AudioEngine& engine, const ScriptEvent& event,
                                        const std::map<std::string, SoundId>& assets,
                                        std::map<std::string, VoiceId>& voices) {
  switch (event.kind) {
    case ScriptEventKind::Play: return ExecutePlayEvent(engine, event, assets, voices);
    case ScriptEventKind::Stop:
      if (const auto it = voices.find(event.voiceAlias); it != voices.end()) {
        engine.stop(it->second, event.scalarValue);
      }
      return {};
    case ScriptEventKind::Music: return ExecuteMusicEvent(engine, event, assets);
    case ScriptEventKind::StopMusic: engine.stopMusic(event.scalarValue); return {};
    case ScriptEventKind::GroupVolume:
      engine.setGroupVolume(event.group, event.scalarValue);
      return {};
    case ScriptEventKind::GroupMute: engine.setGroupMuted(event.group, event.boolValue); return {};
    case ScriptEventKind::GroupPause:
      engine.setGroupPaused(event.group, event.boolValue);
      return {};
    case ScriptEventKind::GroupLimit:
      engine.setGroupVoiceLimit(event.group, event.uintValue);
      return {};
  }
  return {};
}

double ResolveDurationSeconds(const ParsedScript& script, double overrideSeconds) {
  if (overrideSeconds >= 0.0) {
    return overrideSeconds;
  }
  if (script.durationSeconds >= 0.0) {
    return script.durationSeconds;
  }
  double maxEventTime = 0.0;
  for (const ScriptEvent& event : script.events) {
    maxEventTime = std::max(maxEventTime, event.timeSeconds);
  }
  return maxEventTime + 0.5;
}

Expected<void, AudioError> RenderTimeline(AudioEngine& engine,
                                          const std::vector<ScriptEvent>& events,
                                          const std::map<std::string, SoundId>& assets,
                                          uint32_t sampleRateHz, uint64_t totalFrames,
                                          std::vector<float>& samples) {
  std::map<std::string, VoiceId> namedVoices;
  uint64_t cursorFrame = 0;
  for (const ScriptEvent& event : events) {
    const uint64_t eventFrame =
        static_cast<uint64_t>(std::round(event.timeSeconds * static_cast<double>(sampleRateHz)));
    if (eventFrame > totalFrames) {
      break;
    }
    if (eventFrame > cursorFrame) {
      const std::span<float> slice(samples.data() + static_cast<size_t>(cursorFrame * 2u),
                                   static_cast<size_t>((eventFrame - cursorFrame) * 2u));
      if (Expected<void, AudioError> rendered = engine.renderFrames(slice); !rendered.has_value()) {
        return rendered;
      }
      cursorFrame = eventFrame;
    }
    if (Expected<void, AudioError> ran = ExecuteEvent(engine, event, assets, namedVoices);
        !ran.has_value()) {
      return ran;
    }
  }
  if (cursorFrame < totalFrames) {
    const std::span<float> tail(samples.data() + static_cast<size_t>(cursorFrame * 2u),
                                static_cast<size_t>((totalFrames - cursorFrame) * 2u));
    return engine.renderFrames(tail);
  }
  return {};
}

}  // namespace

Expected<RenderedAudioScript, AudioError> RenderAudioEventScript(
    std::string_view scriptText, const EventScriptRenderOptions& options) {
  Expected<ParsedScript, AudioError> parsed = ParseScriptText(scriptText);
  if (!parsed.has_value()) {
    return Unexpected(std::move(parsed).error());
  }

  const uint32_t sampleRateHz =
      options.sampleRateOverrideHz > 0 ? options.sampleRateOverrideHz : parsed->sampleRateHz;
  const double durationSeconds = ResolveDurationSeconds(*parsed, options.durationOverrideSeconds);
  if (!std::isfinite(durationSeconds) || durationSeconds > kMaxRenderDurationSeconds) {
    return Unexpected(
        AudioError{AudioErrorCode::LimitExceeded, "Script render duration exceeds 600s limit"});
  }

  AudioEngineConfig engineConfig;
  engineConfig.output.type = AudioOutputType::Null;
  engineConfig.output.sampleRateHz = sampleRateHz;
  engineConfig.loadLimits = options.loadLimits;

  Expected<std::unique_ptr<AudioEngine>, AudioError> engine = AudioEngine::Create(engineConfig);
  if (!engine.has_value()) {
    return Unexpected(std::move(engine).error());
  }

  Expected<std::map<std::string, SoundId>, AudioError> assets =
      LoadAllAssets(**engine, parsed->assets, sampleRateHz, options.assetBaseDir);
  if (!assets.has_value()) {
    return Unexpected(std::move(assets).error());
  }

  std::stable_sort(
      parsed->events.begin(), parsed->events.end(),
      [](const ScriptEvent& a, const ScriptEvent& b) { return a.timeSeconds < b.timeSeconds; });

  const uint64_t totalFrames =
      static_cast<uint64_t>(std::round(durationSeconds * static_cast<double>(sampleRateHz)));
  RenderedAudioScript output;
  output.sampleRateHz = sampleRateHz;
  output.samples.assign(static_cast<size_t>(totalFrames * 2u), 0.0f);

  if (Expected<void, AudioError> rendered = RenderTimeline(
          **engine, parsed->events, *assets, sampleRateHz, totalFrames, output.samples);
      !rendered.has_value()) {
    return Unexpected(std::move(rendered).error());
  }
  return output;
}

}  // namespace donner::engine
