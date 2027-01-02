#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/engine/anim/AnimLimits.h"
#include "donner/engine/anim/RigFormat.h"
#include "donner/engine/anim/RigPreviewRenderer.h"
#include "donner/engine/anim/TestCharacter.h"

namespace {

using donner::Expected;
using donner::Unexpected;
using donner::engine::AnimError;
using donner::engine::AnimErrorCode;
using donner::engine::AnimLimits;
using donner::engine::Clip;
using donner::engine::LoadedRig;
using donner::engine::LoadRigFromSvg;
using donner::engine::ParseClipLibraryFromJson;
using donner::engine::RenderClipStrip;
using donner::engine::StripRenderOptions;
using donner::engine::TestCharacterRigSvg;
using donner::engine::WriteBitmapPng;

struct CliOptions {
  bool builtin = false;
  bool listClips = false;
  std::string rigPath;
  std::string clipsPath;
  std::string clipName = "idle";
  std::string outPath;
  StripRenderOptions render;
  std::vector<std::pair<std::string, std::string>> slotOverrides;
  std::vector<std::pair<std::string, std::string>> colorOverrides;
};

void PrintUsage() {
  std::cerr << "Usage: rig_preview (--builtin | --rig <file.svg>) [--clips <file.json>]\n"
            << "                   [--clip <name>] [--frames <N>] [--width <W>] [--height <H>]\n"
            << "                   [--slot <slot=option>] [--color <var=#hex>] [--list-clips]\n"
            << "                   --out <strip.png>\n";
}

bool ParseIntArg(std::string_view text, int& out) {
  const auto res = std::from_chars(text.data(), text.data() + text.size(), out);
  return res.ec == std::errc{} && res.ptr == text.data() + text.size();
}

bool ParseKeyValue(std::string_view text, std::pair<std::string, std::string>& out) {
  const std::size_t eq = text.find('=');
  if (eq == std::string_view::npos || eq == 0u) {
    return false;
  }
  out = {std::string(text.substr(0, eq)), std::string(text.substr(eq + 1u))};
  return true;
}

Expected<std::string, AnimError> ReadFileBounded(const std::string& path, std::size_t maxBytes) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file.is_open()) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Could not open file: " + path});
  }
  const std::streamoff size = file.tellg();
  if (size < 0 || static_cast<std::size_t>(size) > maxBytes) {
    return Unexpected(
        AnimError{AnimErrorCode::InputTooLarge, "File exceeds maxInputBytes: " + path});
  }
  file.seekg(0, std::ios::beg);
  std::string content(static_cast<std::size_t>(size), '\0');
  if (size > 0 && !file.read(content.data(), size)) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Failed reading file: " + path});
  }
  return content;
}

bool ApplyKeyValueOption(std::string_view flag, std::string_view val, CliOptions& opts) {
  std::pair<std::string, std::string> kv;
  if (!ParseKeyValue(val, kv)) {
    return false;
  }
  if (flag == "--slot") {
    opts.slotOverrides.push_back(std::move(kv));
    return true;
  }
  if (flag == "--color") {
    opts.colorOverrides.push_back(std::move(kv));
    return true;
  }
  return false;
}

bool ApplyOptionWithArg(std::string_view flag, std::string_view val, CliOptions& opts) {
  if (flag == "--rig") {
    opts.rigPath = std::string(val);
    return true;
  }
  if (flag == "--clips") {
    opts.clipsPath = std::string(val);
    return true;
  }
  if (flag == "--clip") {
    opts.clipName = std::string(val);
    return true;
  }
  if (flag == "--out") {
    opts.outPath = std::string(val);
    return true;
  }
  if (flag == "--frames") {
    return ParseIntArg(val, opts.render.frameCount);
  }
  if (flag == "--width") {
    return ParseIntArg(val, opts.render.frameWidth);
  }
  if (flag == "--height") {
    return ParseIntArg(val, opts.render.frameHeight);
  }
  return ApplyKeyValueOption(flag, val, opts);
}

bool ParseArgs(int argc, char** argv, CliOptions& opts) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--builtin") {
      opts.builtin = true;
    } else if (arg == "--list-clips") {
      opts.listClips = true;
    } else if (arg == "--help" || arg == "-h") {
      return false;
    } else if (i + 1 < argc) {
      if (!ApplyOptionWithArg(arg, argv[++i], opts)) {
        return false;
      }
    } else {
      return false;
    }
  }
  return opts.builtin || !opts.rigPath.empty();
}

Expected<LoadedRig, AnimError> LoadRigWithExternalClips(const CliOptions& opts,
                                                        const AnimLimits& limits) {
  std::string rigSource;
  if (opts.builtin) {
    rigSource = std::string(TestCharacterRigSvg());
  } else {
    auto file = ReadFileBounded(opts.rigPath, limits.maxInputBytes);
    if (!file.has_value()) {
      return Unexpected(file.error());
    }
    rigSource = std::move(*file);
  }
  auto loaded = LoadRigFromSvg(rigSource, limits);
  if (!loaded.has_value()) {
    return Unexpected(loaded.error());
  }
  if (!opts.clipsPath.empty()) {
    auto jsonFile = ReadFileBounded(opts.clipsPath, limits.maxInputBytes);
    if (!jsonFile.has_value()) {
      return Unexpected(jsonFile.error());
    }
    auto clips = ParseClipLibraryFromJson(*jsonFile, limits);
    if (!clips.has_value()) {
      return Unexpected(clips.error());
    }
    for (auto& [name, clip] : *clips) {
      loaded->clips[name] = std::move(clip);
    }
  }
  return loaded;
}

void ApplyCliOverrides(const CliOptions& opts, LoadedRig& rig) {
  for (const auto& [slot, option] : opts.slotOverrides) {
    (void)rig.skeleton.setSlot(slot, option);
  }
  for (const auto& [varName, color] : opts.colorOverrides) {
    rig.skeleton.setColorVariable(varName, color);
  }
}

int RunPreview(const CliOptions& opts) {
  const AnimLimits limits;
  auto loaded = LoadRigWithExternalClips(opts, limits);
  if (!loaded.has_value()) {
    std::cerr << loaded.error() << "\n";
    return 1;
  }
  LoadedRig& rig = *loaded;

  if (opts.listClips) {
    for (const auto& [name, clip] : rig.clips) {
      std::cout << name << " (" << clip.effectiveDuration() << "s" << (clip.loop ? ", loop" : "")
                << ")\n";
    }
    return 0;
  }

  ApplyCliOverrides(opts, rig);
  const Clip* clip = rig.findClip(opts.clipName);
  if (clip == nullptr || opts.outPath.empty()) {
    std::cerr << (clip == nullptr ? ("Clip not found: " + opts.clipName)
                                  : "Missing --out <strip.png>")
              << "\n";
    return 1;
  }

  auto strip = RenderClipStrip(rig, *clip, opts.render);
  if (!strip.has_value()) {
    std::cerr << strip.error() << "\n";
    return 1;
  }
  if (auto writeErr = WriteBitmapPng(opts.outPath, *strip); !writeErr.has_value()) {
    std::cerr << writeErr.error() << "\n";
    return 1;
  }
  std::cout << "Wrote " << opts.outPath << " (" << strip->dimensions.x << "x" << strip->dimensions.y
            << ")\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  CliOptions opts;
  if (!ParseArgs(argc, argv, opts)) {
    PrintUsage();
    return 2;
  }
  return RunPreview(opts);
}
