#include "donner/svg/components/resources/StylesheetImportLoader.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/css/parser/StylesheetParser.h"
#include "donner/svg/resources/UrlReference.h"

namespace donner::svg::components {
namespace {

using testing::AllOf;
using testing::Each;
using testing::ElementsAre;
using testing::IsEmpty;
using testing::Le;
using testing::SizeIs;

constexpr std::string_view kDocumentUrl = "https://example.test/icons/drawing.svg";
constexpr int kReferences = 500;

std::string Repeat(std::string_view text) {
  std::string result;
  for (int i = 0; i < kReferences; ++i) {
    result += text;
  }
  return result;
}

struct LoadResult {
  std::vector<css::Stylesheet> sheets;
  std::vector<std::string> fetched;    //!< Every URL that was fetched.
  std::uint64_t baseUrlBytesRead = 0;  //!< See \ref BaseUrlBytesReadForTesting.
};

/// Load a style sheet that imports \p url, which contains \p css.
LoadResult LoadImportedSheet(const std::string& url, std::string_view css) {
  LoadResult result;
  const StylesheetImportFetch fetch = [&](std::string_view fetchedUrl, std::size_t) {
    result.fetched.emplace_back(fetchedUrl);
    UrlLoader::Result loaded;
    loaded.data.assign(css.begin(), css.end());
    return std::variant<UrlLoader::Result, RcString>(std::move(loaded));
  };
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  const css::Stylesheet root =
      css::parser::StylesheetParser::Parse("@import \"" + url + "\";", warnings);
  StylesheetImportBudget budget;
  const std::uint64_t before = BaseUrlBytesReadForTesting();
  result.sheets = LoadStylesheetImports(root, css::MediaEnvironment{}, fetch, budget, warnings,
                                        /*origins=*/nullptr, kDocumentUrl);
  result.baseUrlBytesRead = BaseUrlBytesReadForTesting() - before;
  return result;
}

/// Every unquoted `url()` at the top level of a declaration in \p sheet.
std::vector<std::string> UrlValues(const css::Stylesheet& sheet) {
  std::vector<std::string> result;
  for (const css::SelectorRule& rule : sheet.rules()) {
    for (const css::Declaration& declaration : rule.declarations) {
      for (const css::ComponentValue& value : declaration.values) {
        if (const auto* url = value.tryGetToken<css::Token::Url>()) {
          result.push_back(url->value.str());
        }
      }
    }
  }
  return result;
}

// The URL of a data: sheet is the whole sheet. Work for each reference in the sheet must not
// depend on it, or a sheet of a few megabytes takes minutes.
TEST(StylesheetImportLoader, ReferencesInADataSheetDoNotReadItsUrl) {
  const std::string url = "data:text/css," + std::string(10000, 'a');
  const LoadResult result =
      LoadImportedSheet(url, Repeat("@import \"nested.css\";") +
                                 Repeat("@font-face { font-family: f; src: url(font.woff2) }") +
                                 Repeat("rect { fill: url(drawing.svg#g) }"));

  EXPECT_THAT(result.fetched, ElementsAre(url)) << "a nested import has no URL";
  ASSERT_THAT(result.sheets, SizeIs(1));
  EXPECT_THAT(result.sheets[0].imports(), SizeIs(kReferences));
  ASSERT_THAT(result.sheets[0].fontFaces(), SizeIs(kReferences));
  for (const css::FontFace& fontFace : result.sheets[0].fontFaces()) {
    ASSERT_THAT(fontFace.sources, IsEmpty());
  }
  EXPECT_THAT(UrlValues(result.sheets[0]), AllOf(SizeIs(kReferences), Each("")));
  // The sheet URL is read once, to find that it cannot be a base URL. The other base URL is the
  // short one of the document, which each url() in a declaration is compared with once.
  EXPECT_THAT(result.baseUrlBytesRead, Le(url.size() + kReferences * kDocumentUrl.size()));
}

// A URL that is too long to compare with that of the document is not read for each declaration.
TEST(StylesheetImportLoader, DeclarationsDoNotReadAVeryLongSheetUrl) {
  const std::string url = "https://example.test/" + std::string(10000, 'a') + "/theme.css";
  const LoadResult result = LoadImportedSheet(
      url, Repeat("rect { fill: url(drawing.svg#g) }") + "rect { fill: url(other.svg#g) }" +
               "rect { fill: url(https://example.test/icons/drawing.svg#g) }");

  ASSERT_THAT(result.sheets, SizeIs(1));
  std::vector<std::string> expected(kReferences, "");
  expected.insert(expected.end(), {"other.svg#g", "#g"});
  EXPECT_EQ(UrlValues(result.sheets[0]), expected);
  // The sheet URL is read once, to find that it can be a base URL. Each of the relative references
  // is compared once with the short URL of the document; the absolute one needs no base URL.
  EXPECT_THAT(result.baseUrlBytesRead, Le(url.size() + (kReferences + 1) * kDocumentUrl.size()));
}

// A sheet can have tens of thousands of values, so comparing one must not read the sheet URL.
TEST(StylesheetImportLoader, ComparingValuesDoesNotReadTheSheetUrl) {
  const std::string url = "https://example.test/" + std::string(970, 'a') + "/theme.css";
  std::string values;
  for (int i = 0; i < 20; ++i) {
    values += " url(other.svg#g)";
  }
  const LoadResult result = LoadImportedSheet(url, Repeat("rect { fill:" + values + " }"));

  ASSERT_THAT(result.sheets, SizeIs(1));
  EXPECT_THAT(UrlValues(result.sheets[0]), AllOf(SizeIs(20 * kReferences), Each("other.svg#g")));
  EXPECT_THAT(result.baseUrlBytesRead, Le(20 * kReferences * kDocumentUrl.size()));
}

// A value that names the document only relative to the document is resolved against the sheet URL.
// The result can be short although the sheet URL is long, so the limit counts what is read.
TEST(StylesheetImportLoader, ResolvingValuesHasATotalLimit) {
  const std::string url = "https://example.test/b/" + std::string(4000, 'a') + "/theme.css";
  std::string values;
  for (int i = 0; i < 20; ++i) {
    values += " url(../icons/drawing.svg#g)";
  }
  const LoadResult result = LoadImportedSheet(url, Repeat("rect { fill:" + values + " }"));

  ASSERT_THAT(result.sheets, SizeIs(1));
  const std::vector<std::string> urls = UrlValues(result.sheets[0]);
  ASSERT_THAT(urls, SizeIs(20 * kReferences));
  EXPECT_EQ(urls.front(), "https://example.test/b/icons/drawing.svg#g");
  EXPECT_THAT(result.baseUrlBytesRead,
              Le(StylesheetImportBudget::kMaximumBytes + 20 * kReferences * kDocumentUrl.size()));
}

}  // namespace
}  // namespace donner::svg::components
