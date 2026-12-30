#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/script/ScriptLimits.h"
#include "donner/svg/renderer/RendererImage.h"
#include "donner/svg/renderer/tests/RendererImageTestUtils.h"
#include "donner/svg/tool/DonnerSvgTool.h"

namespace donner::svg {
namespace {

#ifdef DONNER_SCRIPTING_ENABLED
constexpr bool kScripting = true;
#else
constexpr bool kScripting = false;
#endif

class DonnerSvgToolScriptsTest : public testing::Test {
protected:
  void SetUp() override { std::filesystem::create_directories(dir_); }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  /// Run the tool for a rectangle and \p contents. Returns what it prints.
  std::string run(std::string_view fill, std::string_view contents,
                  const std::vector<std::string>& options) {
    // A slow computer must not end the scripts.
    script::ScriptLimits limits;
    limits.runTime = std::chrono::hours(1);
    limits.loadTime = std::chrono::hours(1);
    const std::string input = (dir_ / "input.svg").string();
    std::ofstream(input) << "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4'>"
                         << "<rect id='r' width='4' height='4' fill='" << fill << "'/>" << contents
                         << "</svg>";
    std::vector<std::string> arguments = {"donner-cli", input};
    arguments.insert(arguments.end(), options.begin(), options.end());
    std::vector<char*> argv;
    for (std::string& argument : arguments) {
      argv.push_back(argument.data());
    }
    std::ostringstream out;
    std::ostringstream err;
    EXPECT_EQ(RunDonnerSvgTool(static_cast<int>(argv.size()), argv.data(), out, err, limits), 0)
        << err.str();
    return out.str();
  }

  /// Get the image that the tool makes of a rectangle and \p contents. It is empty after an error.
  RendererBitmap render(std::string_view fill, std::string_view contents,
                        std::vector<std::string> options = {}) {
    const std::string output = file("output.png");
    options.insert(options.end(), {"--output", output});
    run(fill, contents, options);
    std::optional<Image> image = RendererImageTestUtils::readRgbaImageFromPngFile(output.c_str());
    EXPECT_TRUE(image.has_value());
    // INVARIANT: Without this, the next image of the test could be an old file.
    std::filesystem::remove(output);
    RendererBitmap bitmap;
    if (image) {
      bitmap.dimensions = Vector2i(image->width, image->height);
      bitmap.rowBytes = image->strideInPixels * 4;
      bitmap.pixels = std::move(image->data);
      bitmap.alphaType = AlphaType::Unpremultiplied;
    }
    return bitmap;
  }

  /// Get the path of a file in the directory of the test.
  std::string file(std::string_view name) const { return (dir_ / name).string(); }

private:
  std::filesystem::path dir_ =
      std::filesystem::path(testing::TempDir()) / "donner_svg_tool_scripts_tests";
};

TEST_F(DonnerSvgToolScriptsTest, NoScriptsTurnsScriptsOff) {
  constexpr std::string_view kScript =
      "<script>document.getElementById('r').setAttribute('fill', 'lime')</script>";
  const RendererBitmap red = render("red", "");
  const RendererBitmap lime = render("lime", "");
  ASSERT_THAT(editor::tests::IdentityMismatchCount(red, lime, "red_and_lime"), testing::Gt(0));

  const auto identity = editor::tests::PixelmatchIdentityParams();
  editor::tests::CompareBitmapToBitmap(render("red", kScript), kScripting ? lime : red,
                                       "tool_with_script", identity);
  editor::tests::CompareBitmapToBitmap(render("red", kScript, {"--no-scripts"}), red,
                                       "tool_with_no_scripts", identity);
}

TEST_F(DonnerSvgToolScriptsTest, GifFramesRunScriptsOnceAndPrintTheirErrors) {
  constexpr std::string_view kScript = R"svg(<script>
    let frames = 0;
    requestAnimationFrame(function next() {
      requestAnimationFrame(next);
      throw new Error('frame ' + ++frames);
    });
  </script>)svg";
  const std::string printed =
      run("red", kScript, {"--gif", file("output.gif"), "--end", "0.2", "--fps", "10"});
  using testing::HasSubstr;
  using testing::Not;
  if (kScripting) {
    EXPECT_THAT(printed, HasSubstr("Error: frame 1"));
    EXPECT_THAT(printed, HasSubstr("Error: frame 2"));
  }
  EXPECT_THAT(printed, Not(HasSubstr("Error: frame 3")));
}

TEST_F(DonnerSvgToolScriptsTest, PreviewRunsUntilTheLastTimer) {
  constexpr std::string_view kScript =
      "<script>setTimeout(() => { throw new Error('timer') }, 20)</script>";
  const std::string printed = run("red", kScript, {"--preview", "--end", "0.1"});
  if (kScripting) {
    EXPECT_THAT(printed, testing::HasSubstr("Error: timer"));
  }
}

/// @test A timer that is due more often than `--fps` does not draw more frames.
TEST_F(DonnerSvgToolScriptsTest, PreviewDrawsShortTimersAtTheFrameRate) {
  const std::string printed = run("red", "<script>setInterval(() => {}, 1)</script>",
                                  {"--preview", "--end", "0.35", "--fps", "10"});
  int frames = 0;
  constexpr std::string_view kStartOfFrame = "\x1b[?2026h";
  for (std::size_t at = printed.find(kStartOfFrame); at != std::string::npos;
       at = printed.find(kStartOfFrame, at + 1)) {
    ++frames;
  }
  // At 0.1, 0.2 and 0.3 seconds, and just before the end.
  EXPECT_THAT(frames, testing::Eq(kScripting ? 4 : 0));
}

TEST_F(DonnerSvgToolScriptsTest, PreviewRunsTimersBetweenTheLastFrameAndTheEnd) {
  constexpr std::string_view kScript = R"svg(<script>
    for (const time of [80, 95, 120]) {
      setTimeout(() => { throw new Error('timer ' + time) }, time);
    }
  </script>)svg";
  const std::string printed = run("red", kScript, {"--preview", "--end", "0.1"});
  if (kScripting) {
    EXPECT_THAT(printed, testing::HasSubstr("Error: timer 80"));
    EXPECT_THAT(printed, testing::HasSubstr("Error: timer 95"));
  }
  EXPECT_THAT(printed, testing::Not(testing::HasSubstr("Error: timer 120")));
}

}  // namespace
}  // namespace donner::svg
