/// @file
/// Constrained-stack runtime high-water-mark tests and adversarial deep-nesting/cycle stress tests.
///
/// Exercises XML, CSS, SVG DOM/systems, `<tspan>`, `<use>`, `<filter>`, gradient/pattern `href`
/// chains and cycles, path parsing/Bezier subdivision, and TinySkia rendering inside 256 KiB and
/// 512 KiB pthread stacks (with separate ASan thresholds).

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "donner/base/BezierUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Path.h"
#include "donner/base/PathOps.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/benchmarks/StackUsageHarness.h"
#include "donner/css/CSS.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererTinySkia.h"

namespace donner::benchmarks::stack_usage {
namespace {

using testing::Ge;
using testing::Gt;
using testing::Le;
using testing::Not;

constexpr std::size_t kStack256KiB = 256u * 1024u;
constexpr std::size_t kStack512KiB = 512u * 1024u;
constexpr std::size_t kAsanStack1MiB = 1024u * 1024u;

std::size_t BudgetStackSize(std::size_t nonAsanBytes, std::size_t asanBytes) {
  return IsAddressSanitizerBuild() ? asanBytes : nonAsanBytes;
}

void EmitStackReport(const char* name, const StackRunResult& result) {
  std::fprintf(stderr, "STACK_USAGE case=%s asan=%d canary=%d usable=%zu peak=%zu\n", name,
               result.asanBuild ? 1 : 0, result.canaryUsed ? 1 : 0, result.usableStackBytes,
               result.peakStackBytes);
}

void ExpectBoundedRun(const char* name, const StackRunResult& result) {
  ASSERT_TRUE(result.started) << "thread failed to start for " << name;
  EmitStackReport(name, result);
  if (result.canaryUsed) {
    EXPECT_THAT(result.peakStackBytes, Gt(0u));
    EXPECT_THAT(result.peakStackBytes, Le(result.usableStackBytes));
  }
}

[[gnu::noinline]] void ConsumeStackBytes(std::size_t bytes) {
  auto* block = static_cast<volatile char*>(__builtin_alloca(bytes));
  block[0] = 0x5A;
  block[bytes - 1] = 0x5A;
  (void)block[0];
}

std::string MakeDeepSvgGroups(std::size_t depth) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">)";
  source.reserve(source.size() + depth * 8 + 32);
  for (std::size_t i = 0; i < depth; ++i) {
    source += "<g>";
  }
  source += R"(<rect width="8" height="8"/>)";
  for (std::size_t i = 0; i < depth; ++i) {
    source += "</g>";
  }
  source += "</svg>";
  return source;
}

std::string MakeDeepXmlEntities(std::size_t depth) {
  std::string source = "<!DOCTYPE svg [";
  for (std::size_t i = 0; i < depth; ++i) {
    source += "<!ENTITY e" + std::to_string(i) + " '";
    if (i == 0) {
      source += "leaf";
    } else {
      source += "&e" + std::to_string(i - 1) + ";";
    }
    source += "'>";
  }
  source +=
      "]><svg xmlns=\"http://www.w3.org/2000/svg\">&e" + std::to_string(depth - 1) + ";</svg>";
  return source;
}

std::string MakeDeepCssBlocks(std::size_t depth) {
  std::string css;
  css.reserve(depth * 2 + 16);
  css += "a { ";
  for (std::size_t i = 0; i < depth; ++i) {
    css += "(";
  }
  css += "1";
  for (std::size_t i = 0; i < depth; ++i) {
    css += ")";
  }
  css += " }";
  return css;
}

std::string MakeDeepCssCalc(std::size_t depth) {
  std::string css = "rect { width: ";
  for (std::size_t i = 0; i < depth; ++i) {
    css += "calc(";
  }
  css += "1px";
  for (std::size_t i = 0; i < depth; ++i) {
    css += " + 1px)";
  }
  css += "; }";
  return css;
}

std::string MakeCssVarChainSvg(std::size_t depth, bool cycle) {
  std::string css = ":root {";
  for (std::size_t i = 0; i < depth; ++i) {
    css += "--v" + std::to_string(i) + ": ";
    if (i + 1 < depth) {
      css += "var(--v" + std::to_string(i + 1) + ")";
    } else if (cycle) {
      css += "var(--v0)";
    } else {
      css += "#ff0000";
    }
    css += ";";
  }
  css += "} rect { fill: var(--v0); }";
  return "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><style>" + css +
         "</style><rect width='8' height='8'/></svg>";
}

std::string MakeDeepTspans(std::size_t depth) {
  std::string source =
      R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><text y="16">)";
  for (std::size_t i = 0; i < depth; ++i) {
    source += "<tspan>";
  }
  source += "x";
  for (std::size_t i = 0; i < depth; ++i) {
    source += "</tspan>";
  }
  source += "</text></svg>";
  return source;
}

std::string MakeUseChainSvg(std::size_t length, bool cycle) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><defs>)";
  for (std::size_t i = 0; i < length; ++i) {
    source += "<g id='u" + std::to_string(i) + "'><use href='#";
    if (i + 1 < length) {
      source += "u" + std::to_string(i + 1);
    } else if (cycle) {
      source += "u0";
    } else {
      source += "leaf";
    }
    source += "'/></g>";
  }
  source += R"(<rect id="leaf" width="4" height="4"/></defs><use href="#u0"/></svg>)";
  return source;
}

std::string MakeFilterChainSvg(std::size_t length, bool cycle) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><defs>)";
  for (std::size_t i = 0; i < length; ++i) {
    source += "<filter id='f" + std::to_string(i) + "'";
    if (i + 1 < length) {
      source += " href='#f" + std::to_string(i + 1) + "'";
    } else if (cycle) {
      source += " href='#f0'";
    }
    source += "><feOffset dx='1'/></filter>";
  }
  source += R"svg(</defs><rect width="8" height="8" filter="url(#f0)"/></svg>)svg";
  return source;
}

std::string MakeGradientChainSvg(std::size_t length, bool cycle) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><defs>)";
  for (std::size_t i = 0; i < length; ++i) {
    source += "<linearGradient id='g" + std::to_string(i) + "'";
    if (i + 1 < length) {
      source += " href='#g" + std::to_string(i + 1) + "'";
    } else if (cycle) {
      source += " href='#g0'";
    }
    source += ">";
    if (i + 1 == length && !cycle) {
      source += R"(<stop offset="0%" stop-color="red"/><stop offset="100%" stop-color="blue"/>)";
    }
    source += "</linearGradient>";
  }
  source += R"svg(</defs><rect width="16" height="16" fill="url(#g0)"/></svg>)svg";
  return source;
}

std::string MakePatternChainSvg(std::size_t length, bool cycle) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><defs>)";
  for (std::size_t i = 0; i < length; ++i) {
    source += "<pattern id='p" + std::to_string(i) + "' width='8' height='8'";
    if (i + 1 < length) {
      source += " href='#p" + std::to_string(i + 1) + "'";
    } else if (cycle) {
      source += " href='#p0'";
    }
    source += ">";
    if (i + 1 == length && !cycle) {
      source += R"(<rect width="4" height="4" fill="green"/>)";
    }
    source += "</pattern>";
  }
  source += R"svg(</defs><rect width="16" height="16" fill="url(#p0)"/></svg>)svg";
  return source;
}

TEST(StackUsageHarnessTest, MeasuresCanaryHighWaterMark) {
  constexpr std::size_t kProbeBytes = 16u * 1024u;
  const StackRunResult result = RunOnConstrainedStack(BudgetStackSize(kStack256KiB, kAsanStack1MiB),
                                                      [] { ConsumeStackBytes(kProbeBytes); });
  ASSERT_TRUE(result.started);
  EmitStackReport("harness_probe_16k", result);
  if (result.canaryUsed) {
    EXPECT_THAT(result.peakStackBytes, Ge(kProbeBytes));
    EXPECT_THAT(result.peakStackBytes, Le(result.usableStackBytes));
  }
}

TEST(StackRecursionTest, XmlDeepNesting100To10000IsBounded) {
  constexpr std::size_t kMaxDepth =
      static_cast<std::size_t>(xml::XMLParser::Options::kDefaultMaximumNestingDepth);
  for (const std::size_t depth : {std::size_t{100}, std::size_t{1000}, std::size_t{10000}}) {
    const std::string xml = MakeDeepSvgGroups(depth);
    const std::string label = "xml_depth_" + std::to_string(depth);
    const StackRunResult result =
        RunOnConstrainedStack(BudgetStackSize(kStack256KiB, kAsanStack1MiB), [&xml, depth] {
          auto parsed = xml::XMLParser::Parse(xml);
          if (depth <= kMaxDepth) {
            EXPECT_THAT(parsed, NoParseError());
          } else {
            EXPECT_THAT(parsed, Not(NoParseError()));
          }
        });
    ExpectBoundedRun(label.c_str(), result);
  }
}

TEST(StackRecursionTest, XmlDeepEntityChainsAreBounded) {
  for (const std::size_t depth : {std::size_t{100}, std::size_t{1000}}) {
    const std::string xml = MakeDeepXmlEntities(depth);
    const std::string label = "xml_entity_" + std::to_string(depth);
    const StackRunResult result =
        RunOnConstrainedStack(BudgetStackSize(kStack256KiB, kAsanStack1MiB), [&xml] {
          xml::XMLParser::Options options;
          options.parseCustomEntities = true;
          ParseWarningSink warnings;
          auto parsed = xml::XMLParser::Parse(xml, warnings, options);
          EXPECT_THAT(parsed, NoParseError());
          EXPECT_TRUE(warnings.hasWarnings());
        });
    ExpectBoundedRun(label.c_str(), result);
  }
}

TEST(StackRecursionTest, CssDeepBlocksCalcAndVarChainsAreBounded) {
  for (const std::size_t depth : {std::size_t{100}, std::size_t{1000}, std::size_t{10000}}) {
    const std::string blocks = MakeDeepCssBlocks(depth);
    const std::string blockLabel = "css_blocks_" + std::to_string(depth);
    const StackRunResult blockResult =
        RunOnConstrainedStack(BudgetStackSize(kStack256KiB, kAsanStack1MiB), [&blocks] {
          ParseWarningSink warnings = ParseWarningSink::Disabled();
          auto sheet = css::CSS::ParseStylesheet(blocks, warnings);
          (void)sheet;
        });
    ExpectBoundedRun(blockLabel.c_str(), blockResult);
  }

  for (const std::size_t depth : {std::size_t{100}, std::size_t{1000}}) {
    const std::string calc = MakeDeepCssCalc(depth);
    const std::string calcLabel = "css_calc_" + std::to_string(depth);
    const StackRunResult calcResult =
        RunOnConstrainedStack(BudgetStackSize(kStack256KiB, kAsanStack1MiB), [&calc] {
          ParseWarningSink warnings = ParseWarningSink::Disabled();
          auto sheet = css::CSS::ParseStylesheet(calc, warnings);
          (void)sheet;
        });
    ExpectBoundedRun(calcLabel.c_str(), calcResult);
  }

  for (const bool cycle : {false, true}) {
    const std::string svg = MakeCssVarChainSvg(1000, cycle);
    const std::string label = cycle ? "css_var_cycle_1000" : "css_var_chain_1000";
    const StackRunResult result =
        RunOnConstrainedStack(BudgetStackSize(kStack512KiB, kAsanStack1MiB), [&svg] {
          ParseWarningSink warnings = ParseWarningSink::Disabled();
          auto parsed = svg::parser::SVGParser::ParseSVG(svg, warnings);
          if (!parsed.hasError()) {
            svg::RendererTinySkia renderer;
            renderer.draw(parsed.result());
          }
        });
    ExpectBoundedRun(label.c_str(), result);
  }
}

TEST(StackRecursionTest, DeepSvgGroupsAndTspansRenderWithin512KiB) {
  for (const std::size_t depth : {std::size_t{100}, std::size_t{240}}) {
    const std::string groups = MakeDeepSvgGroups(depth);
    const std::string groupLabel = "svg_groups_render_" + std::to_string(depth);
    const StackRunResult groupResult =
        RunOnConstrainedStack(BudgetStackSize(kStack512KiB, kAsanStack1MiB), [&groups] {
          ParseWarningSink warnings = ParseWarningSink::Disabled();
          auto parsed = svg::parser::SVGParser::ParseSVG(groups, warnings);
          ASSERT_THAT(parsed, NoParseError());
          svg::RendererTinySkia renderer;
          renderer.draw(parsed.result());
        });
    ExpectBoundedRun(groupLabel.c_str(), groupResult);

    const std::string tspans = MakeDeepTspans(depth);
    const std::string tspanLabel = "svg_tspan_render_" + std::to_string(depth);
    const StackRunResult tspanResult =
        RunOnConstrainedStack(BudgetStackSize(kStack512KiB, kAsanStack1MiB), [&tspans] {
          ParseWarningSink warnings = ParseWarningSink::Disabled();
          auto parsed = svg::parser::SVGParser::ParseSVG(tspans, warnings);
          ASSERT_THAT(parsed, NoParseError());
          svg::RendererTinySkia renderer;
          renderer.draw(parsed.result());
        });
    ExpectBoundedRun(tspanLabel.c_str(), tspanResult);
  }
}

TEST(StackRecursionTest, UseFilterGradientAndPatternChainsAndCyclesAreBounded) {
  struct Case {
    const char* name;
    std::string svg;
  };
  const std::vector<Case> cases = {
      {"use_chain_100", MakeUseChainSvg(100, false)},
      {"use_chain_1000", MakeUseChainSvg(1000, false)},
      {"use_cycle_100", MakeUseChainSvg(100, true)},
      {"filter_chain_100", MakeFilterChainSvg(100, false)},
      {"filter_chain_1000", MakeFilterChainSvg(1000, false)},
      {"filter_cycle_100", MakeFilterChainSvg(100, true)},
      {"gradient_chain_100", MakeGradientChainSvg(100, false)},
      {"gradient_chain_1000", MakeGradientChainSvg(1000, false)},
      {"gradient_cycle_100", MakeGradientChainSvg(100, true)},
      {"pattern_chain_100", MakePatternChainSvg(100, false)},
      {"pattern_chain_1000", MakePatternChainSvg(1000, false)},
      {"pattern_cycle_100", MakePatternChainSvg(100, true)},
  };

  for (const Case& item : cases) {
    const StackRunResult result =
        RunOnConstrainedStack(BudgetStackSize(kStack512KiB, kAsanStack1MiB), [&item] {
          ParseWarningSink warnings = ParseWarningSink::Disabled();
          auto parsed = svg::parser::SVGParser::ParseSVG(item.svg, warnings);
          if (!parsed.hasError()) {
            svg::RendererTinySkia renderer;
            renderer.draw(parsed.result());
          }
        });
    ExpectBoundedRun(item.name, result);
  }
}

TEST(StackRecursionTest, PathAndBezierSubdivisionAreBounded) {
  const StackRunResult result =
      RunOnConstrainedStack(BudgetStackSize(kStack256KiB, kAsanStack1MiB), [] {
        std::vector<Vector2d> out;
        // Extreme oscillatory cubic forcing maximum adaptive subdivision depth.
        ApproximateCubicWithQuadratics({0.0, 0.0}, {1e6, -1e6}, {-1e6, 1e6}, {1.0, 0.0}, 1e-6,
                                       4096u, out);
        EXPECT_THAT(out.size(), Le(std::size_t{4096}));

        PathBuilder builder;
        builder.moveTo({0.0, 0.0});
        for (int i = 0; i < 10000; ++i) {
          const double x = static_cast<double>(i);
          builder.curveTo({x + 0.3, 1000.0}, {x + 0.7, -1000.0}, {x + 1.0, 0.0});
        }
        const Path path = builder.build();
        const Path flattened = path.flatten(0.5);
        EXPECT_THAT(flattened.verbCount(), Gt(0u));
      });
  ExpectBoundedRun("path_bezier_10000", result);
}

}  // namespace
}  // namespace donner::benchmarks::stack_usage
