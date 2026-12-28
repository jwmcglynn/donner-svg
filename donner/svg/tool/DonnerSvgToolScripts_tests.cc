#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/script/ScriptLimits.h"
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

  /// Get the PNG file that the tool makes of a rectangle and \p contents.
  std::string render(std::string_view fill, std::string_view contents,
                     std::vector<std::string> options = {}) {
    const std::string output = file("output.png");
    options.insert(options.end(), {"--output", output});
    run(fill, contents, options);
    std::ifstream stream(output, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), {});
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
  const std::string red = render("red", "");
  const std::string lime = render("lime", "");
  ASSERT_FALSE(red.empty());
  ASSERT_TRUE(red != lime);

  EXPECT_TRUE(render("red", kScript) == (kScripting ? lime : red));
  EXPECT_TRUE(render("red", kScript, {"--no-scripts"}) == red);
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

}  // namespace
}  // namespace donner::svg
