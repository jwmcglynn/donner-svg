#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>

#include "donner/base/FileUtils.h"
#include "donner/engine/audio/AudioEventScript.h"
#include "donner/engine/audio/AudioTypes.h"
#include "donner/engine/audio/WavWriter.h"

namespace {

struct CliOptions {
  std::string eventsPath;
  std::string outputPath;
  uint32_t sampleRateHz = 0;
  double durationSeconds = -1.0;
  donner::engine::WavSampleFormat format = donner::engine::WavSampleFormat::Pcm16;
  bool showHelp = false;
};

void PrintUsage(std::ostream& os) {
  os << "Usage: audio_render --events <script.txt|-> --output <out.wav> "
        "[--sample-rate <hz>] [--duration <seconds>] [--float32]\n";
}

bool ParseArgs(int argc, char** argv, CliOptions& opts) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      opts.showHelp = true;
      return true;
    }
    if (arg == "--float32") {
      opts.format = donner::engine::WavSampleFormat::Float32;
      continue;
    }
    if (i + 1 >= argc) {
      std::cerr << "Missing value for argument: " << arg << "\n";
      return false;
    }
    const std::string val = argv[++i];
    if (arg == "--events") {
      opts.eventsPath = val;
    } else if (arg == "--output") {
      opts.outputPath = val;
    } else if (arg == "--sample-rate") {
      opts.sampleRateHz = static_cast<uint32_t>(std::strtoul(val.c_str(), nullptr, 10));
    } else if (arg == "--duration") {
      opts.durationSeconds = std::strtod(val.c_str(), nullptr);
    } else {
      std::cerr << "Unknown argument: " << arg << "\n";
      return false;
    }
  }
  return !opts.eventsPath.empty() && !opts.outputPath.empty();
}

}  // namespace

int main(int argc, char** argv) {
  CliOptions opts;
  if (!ParseArgs(argc, argv, opts)) {
    PrintUsage(std::cerr);
    return 1;
  }
  if (opts.showHelp) {
    PrintUsage(std::cout);
    return 0;
  }

  std::string scriptText;
  donner::engine::EventScriptRenderOptions renderOpts;
  renderOpts.sampleRateOverrideHz = opts.sampleRateHz;
  renderOpts.durationOverrideSeconds = opts.durationSeconds;

  if (opts.eventsPath == "-") {
    scriptText.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
  } else {
    const std::filesystem::path scriptPath(opts.eventsPath);
    renderOpts.assetBaseDir = scriptPath.parent_path();
    const donner::FileReadResult read = donner::ReadFileBounded(scriptPath, 1024u * 1024u);
    if (const auto* err = std::get_if<donner::FileReadError>(&read)) {
      std::cerr << "Failed to read events script: " << donner::FileReadErrorMessage(*err) << "\n";
      return 1;
    }
    scriptText = std::get<std::string>(read);
  }

  donner::Expected<donner::engine::RenderedAudioScript, donner::engine::AudioError> rendered =
      donner::engine::RenderAudioEventScript(scriptText, renderOpts);
  if (!rendered.has_value()) {
    std::cerr << "Render failed: " << rendered.error() << "\n";
    return 1;
  }

  donner::Expected<void, donner::engine::AudioError> written = donner::engine::WriteWavFile(
      opts.outputPath, rendered->samples, /*channels=*/2u, rendered->sampleRateHz, opts.format);
  if (!written.has_value()) {
    std::cerr << "WAV write failed: " << written.error() << "\n";
    return 1;
  }

  const donner::engine::AudioMetrics metrics =
      donner::engine::MeasureAudio(rendered->samples, rendered->sampleRateHz);
  std::cout << "Rendered " << metrics.totalFrames << " frames at " << rendered->sampleRateHz
            << " Hz (peak=" << metrics.peak << ", rms=" << metrics.rms << ") -> " << opts.outputPath
            << "\n";
  return 0;
}
