/// @file
/// Standalone benchmark CLI printing per-stage allocation totals, size histograms, and RSS.

#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/benchmarks/MemoryProfileTracker.h"
#include "donner/css/CSS.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererTinySkia.h"

namespace donner::benchmarks::memory_profile {
namespace {

std::optional<std::string> ReadFile(std::string_view path) {
  std::ifstream file(std::string(path), std::ios::binary);
  if (!file) {
    return std::nullopt;
  }
  std::ostringstream contents;
  contents << file.rdbuf();
  return contents.str();
}

std::string MakeRepeatedAttributesSvg() {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">)";
  for (int i = 0; i < 256; ++i) {
    source +=
        R"(<rect data-repeated-long-attribute="the-same-long-attribute-value-for-every-rect" )";
    source += "id=\"rect-" + std::to_string(i) + "\" x=\"1\" y=\"2\" width=\"3\" height=\"4\"/>";
  }
  source += "</svg>";
  return source;
}

std::string MakeHeavyCssStylesheet() {
  std::string css;
  for (int i = 0; i < 256; ++i) {
    css += ".c" + std::to_string(i) + " { fill: #123456; stroke: #654321; stroke-width: 1.5px; }\n";
  }
  return css;
}

void RunFixture(std::string_view label, std::string_view svgSource) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  MemoryProfileScope scope;
  svg::SVGDocument document;
  {
    PipelineStageScope xmlScope(PipelineStage::XmlParse);
    auto xmlDoc = xml::XMLParser::Parse(svgSource);
    (void)xmlDoc;
  }
  {
    PipelineStageScope parseScope(PipelineStage::SvgDom);
    auto parsed = svg::parser::SVGParser::ParseSVG(svgSource, warnings);
    if (parsed.hasError()) {
      std::fprintf(stderr, "parse error for %.*s: %.*s\n", static_cast<int>(label.size()),
                   label.data(), static_cast<int>(parsed.error().reason.size()),
                   parsed.error().reason.data());
      return;
    }
    document = std::move(parsed.result());
  }

  svg::RendererTinySkia renderer;
  {
    PipelineStageScope drawScope(PipelineStage::RendererDraw);
    renderer.draw(document);
  }
  {
    PipelineStageScope noopScope(PipelineStage::RerenderNoOp);
    renderer.draw(document);
  }
  {
    PipelineStageScope mutateScope(PipelineStage::RerenderMutate);
    document.svgElement().setTransform(Transform2d::Translate({1.0, 0.0}));
    renderer.draw(document);
  }

  const MemoryProfileSnapshot snapshot = scope.stop();
  const std::string report = FormatMemoryProfileReport(label, snapshot);
  std::fwrite(report.data(), 1, report.size(), stdout);
}

void RunCssFixture() {
  const std::string cssSource = MakeHeavyCssStylesheet();
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  MemoryProfileScope scope;
  {
    PipelineStageScope cssScope(PipelineStage::CssParse);
    auto stylesheet = css::CSS::ParseStylesheet(cssSource, warnings);
    (void)stylesheet;
  }
  const MemoryProfileSnapshot snapshot = scope.stop();
  const std::string report = FormatMemoryProfileReport("css_256_rules", snapshot);
  std::fwrite(report.data(), 1, report.size(), stdout);
}

}  // namespace
}  // namespace donner::benchmarks::memory_profile

int main(int argc, char** argv) {
  using namespace donner::benchmarks::memory_profile;
  if (argc > 1) {
    for (int i = 1; i < argc; ++i) {
      const std::optional<std::string> source = ReadFile(argv[i]);
      if (!source.has_value()) {
        std::fprintf(stderr, "failed to read %s\n", argv[i]);
        return 1;
      }
      RunFixture(argv[i], *source);
    }
    return 0;
  }

  RunCssFixture();
  RunFixture("repeated_attributes", MakeRepeatedAttributesSvg());
  if (const auto splash = ReadFile("donner_splash.svg")) {
    RunFixture("donner_splash", *splash);
  }
  return 0;
}
