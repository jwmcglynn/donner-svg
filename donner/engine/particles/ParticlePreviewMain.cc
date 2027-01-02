#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

#include "donner/base/ParseWarningSink.h"
#include "donner/engine/particles/ParticleJson.h"
#include "donner/engine/particles/ParticleLimits.h"
#include "donner/engine/particles/ParticlePreview.h"
#include "donner/engine/particles/ParticleSvgAttributes.h"
#include "donner/svg/parser/SVGParser.h"

namespace {

using namespace donner::engine;

bool ReadFileBounded(const std::string& path, std::string& out, std::string& error) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) {
    error = "Failed to open input file: " + path;
    return false;
  }
  const std::streamoff size = in.tellg();
  if (size < 0 || static_cast<std::size_t>(size) > ParticleLimits::kMaxJsonBytes) {
    error = "Input file exceeds maximum allowed size";
    return false;
  }
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<std::size_t>(size));
  if (size > 0 && !in.read(out.data(), size)) {
    error = "Failed to read input file: " + path;
    return false;
  }
  return true;
}

void PrintUsage() {
  std::cerr << "Usage: particle_preview [--input <effect.json|effect.svg>] --output <strip.png>\n"
            << "  --frames <N>        Number of frames in strip (default 8)\n"
            << "  --width <px>        Frame width in pixels (default 128)\n"
            << "  --height <px>       Frame height in pixels (default 128)\n"
            << "  --duration <sec>    Simulated duration across strip (default 1.0)\n"
            << "  --fps <hz>          Fixed simulation step rate (default 60)\n"
            << "  --seed <u64>        Deterministic seed override\n"
            << "  --mode <direct|dom> Render path (default direct)\n"
            << "  --bg <#rrggbb[aa]>  Background color (default #12141cff)\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::string inputPath;
  std::string outputPath;
  ParticlePreviewOptions options;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    auto nextArg = [&](std::string_view flag) -> const char* {
      if (i + 1 >= argc) {
        std::cerr << "Missing value for " << flag << "\n";
        return nullptr;
      }
      return argv[++i];
    };

    if (arg == "--help" || arg == "-h") {
      PrintUsage();
      return 0;
    }
    if (arg == "--input" || arg == "-i") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      inputPath = v;
    } else if (arg == "--output" || arg == "-o") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      outputPath = v;
    } else if (arg == "--frames") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      options.frameCount = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10));
    } else if (arg == "--width") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      options.frameWidth = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10));
    } else if (arg == "--height") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      options.frameHeight = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10));
    } else if (arg == "--duration") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      options.durationSeconds = std::strtod(v, nullptr);
    } else if (arg == "--fps") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      const double fps = std::strtod(v, nullptr);
      if (std::isfinite(fps) && fps > 0.0) {
        options.fixedTimestep = 1.0 / fps;
      }
    } else if (arg == "--seed") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      options.seedOverride = static_cast<std::uint64_t>(std::strtoull(v, nullptr, 10));
    } else if (arg == "--mode") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      const std::string_view m(v);
      if (m == "dom") {
        options.renderMode = PreviewRenderMode::Dom;
      } else if (m == "direct") {
        options.renderMode = PreviewRenderMode::Direct;
      } else {
        std::cerr << "Unknown --mode: " << m << "\n";
        return 2;
      }
    } else if (arg == "--bg") {
      const char* v = nextArg(arg);
      if (v == nullptr) {
        return 2;
      }
      auto col = ParticleColor::FromHex(v);
      if (!col) {
        std::cerr << "Invalid --bg color: " << col.error().message << "\n";
        return 2;
      }
      options.backgroundColor = col->toRgba();
    } else {
      std::cerr << "Unknown argument: " << arg << "\n";
      PrintUsage();
      return 2;
    }
  }

  if (outputPath.empty()) {
    PrintUsage();
    return 2;
  }

  ParticleEffectDescription effect;
  std::optional<donner::svg::SVGDocument> loadedSvg;
  if (inputPath.empty()) {
    effect = MakeDefaultPreviewEffect();
  } else {
    std::string contents;
    std::string ioError;
    if (!ReadFileBounded(inputPath, contents, ioError)) {
      std::cerr << ioError << "\n";
      return 1;
    }
    if (inputPath.ends_with(".svg")) {
      donner::ParseWarningSink warnings;
      donner::ParseResult<donner::svg::SVGDocument> parsedSvg =
          donner::svg::parser::SVGParser::ParseSVG(contents, warnings);
      if (parsedSvg.hasError()) {
        std::cerr << "Failed to parse SVG input\n";
        return 1;
      }
      loadedSvg = std::move(parsedSvg.result());
      auto parsedEffect = ParseEffectFromSvgDocument(*loadedSvg);
      if (!parsedEffect) {
        std::cerr << "Failed to parse SVG particle attributes: " << parsedEffect.error() << "\n";
        return 1;
      }
      effect = std::move(*parsedEffect);
    } else {
      auto parsedEffect = ParseParticleEffectJson(contents);
      if (!parsedEffect) {
        std::cerr << "Failed to parse particle JSON: " << parsedEffect.error() << "\n";
        return 1;
      }
      effect = std::move(*parsedEffect);
    }
  }

  const auto result = WriteParticlePreviewStripPng(effect, outputPath, options,
                                                   loadedSvg.has_value() ? &(*loadedSvg) : nullptr);
  if (!result) {
    std::cerr << "Failed to render preview strip: " << result.error() << "\n";
    return 1;
  }
  return 0;
}
