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
  bool limitExceeded = false;          //!< See \ref StylesheetImportBudget::exceeded.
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
  result.limitExceeded = budget.exceeded;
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
  std::vector<std::string> expected(kReferences + 1, "");
  expected.push_back("#g");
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
  const LoadResult result = LoadImportedSheet(url, Repeat("rect { clip-path:" + values + " }"));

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
  EXPECT_TRUE(result.limitExceeded);
}

// A cycle is an error of the sheets, also where the next import would be over a limit.
TEST(StylesheetImportLoader, CycleAtALimitDoesNotExceedIt) {
  const std::string url = "https://example.test/theme.css";
  const auto load = [&](std::string_view lastImport) {
    std::string css;
    for (std::size_t i = 1; i < StylesheetImportBudget::kMaximumImports; ++i) {
      css += "@import \"data:text/css,a\";";
    }
    return LoadImportedSheet(url, css + "@import \"" + std::string(lastImport) + "\";");
  };
  EXPECT_FALSE(load("theme.css").limitExceeded);
  EXPECT_TRUE(load("other.css").limitExceeded);
}

// A file that paint uses is loaded, so its URL must have the base of the sheet.
TEST(StylesheetImportLoader, ResolvesPaintUrlsAgainstTheSheet) {
  const LoadResult result = LoadImportedSheet(
      "css/theme.css",
      "rect { fill: url(paint.svg#g); STROKE: url(../up.svg#g) red; clip-path: url(paint.svg#c) }"
      "rect { fill: url(#own); stroke: url(../drawing.svg#own) }"
      "rect { fill: url(https://cdn.example/a.svg#g); stroke: url(data:image/svg+xml,x#g) }");
  ASSERT_THAT(result.sheets, SizeIs(1));
  EXPECT_THAT(UrlValues(result.sheets[0]),
              ElementsAre("css/paint.svg#g", "up.svg#g", "paint.svg#c", "#own", "#own",
                          "https://cdn.example/a.svg#g", "data:image/svg+xml,x#g"));
}

TEST(StylesheetImportLoader, RebasesCursorUrlsAndLeavesTypeStringsUntouched) {
  const LoadResult result = LoadImportedSheet(
      "css/theme.css",
      R"(rect { cursor: url(hand.png), url("grab.png"), image-set("a.png" 1x type("image/png"), url("b.png") 2x), -webkit-image-set(url(c.png) 1x), pointer })");

  ASSERT_THAT(result.sheets, SizeIs(1));
  ASSERT_THAT(result.sheets[0].rules(), SizeIs(1));
  ASSERT_THAT(result.sheets[0].rules()[0].declarations, SizeIs(1));

  std::vector<std::string> resolvedUrls;
  std::vector<std::string> typeStrings;
  const auto collect = [&](const auto& self, const std::vector<css::ComponentValue>& values,
                           bool insideImageSet, bool insideType) -> void {
    for (const css::ComponentValue& value : values) {
      if (const auto* url = value.tryGetToken<css::Token::Url>()) {
        resolvedUrls.push_back(url->value.str());
      } else if (const auto* str = value.tryGetToken<css::Token::String>()) {
        if (insideType) {
          typeStrings.push_back(str->value.str());
        } else if (insideImageSet) {
          resolvedUrls.push_back(str->value.str());
        }
      } else if (const auto* fn =
                     value.is<css::Function>() ? &value.get<css::Function>() : nullptr) {
        if (fn->name.equalsLowercase("url")) {
          for (const css::ComponentValue& arg : fn->values) {
            if (const auto* str = arg.tryGetToken<css::Token::String>()) {
              resolvedUrls.push_back(str->value.str());
            }
          }
        } else if (fn->name.equalsLowercase("type")) {
          self(self, fn->values, false, true);
        } else if (fn->name.equalsLowercase("image-set") ||
                   fn->name.equalsLowercase("-webkit-image-set")) {
          self(self, fn->values, true, false);
        }
      }
    }
  };
  collect(collect, result.sheets[0].rules()[0].declarations[0].values, false, false);

  EXPECT_THAT(resolvedUrls,
              ElementsAre("css/hand.png", "css/grab.png", "css/a.png", "css/b.png", "css/c.png"));
  EXPECT_THAT(typeStrings, ElementsAre("image/png"));
}

TEST(StylesheetImportLoader, ClearsRelativeCursorUrlsInDataStylesheet) {
  const std::string dataSheetUrl = "data:text/css,";
  const LoadResult result = LoadImportedSheet(
      dataSheetUrl,
      R"(rect { cursor: url(rel.png), image-set("rel-set.png" 1x, "https://cdn.example/abs.png" 2x), url(https://cdn.example/abs2.png), auto })");

  ASSERT_THAT(result.sheets, SizeIs(1));
  ASSERT_THAT(result.sheets[0].rules(), SizeIs(1));
  ASSERT_THAT(result.sheets[0].rules()[0].declarations, SizeIs(1));
  std::vector<std::string> urls;
  const auto collect = [&](const auto& self, const std::vector<css::ComponentValue>& values,
                           bool insideImageSet) -> void {
    for (const css::ComponentValue& value : values) {
      if (const auto* url = value.tryGetToken<css::Token::Url>()) {
        urls.push_back(url->value.str());
      } else if (insideImageSet && value.isToken<css::Token::String>()) {
        urls.push_back(value.tryGetToken<css::Token::String>()->value.str());
      } else if (const auto* fn =
                     value.is<css::Function>() ? &value.get<css::Function>() : nullptr) {
        self(self, fn->values, fn->name.equalsLowercase("image-set"));
      }
    }
  };
  collect(collect, result.sheets[0].rules()[0].declarations[0].values, false);
  EXPECT_THAT(urls,
              ElementsAre("", "", "https://cdn.example/abs.png", "https://cdn.example/abs2.png"));
}

TEST(StylesheetImportLoader, RebasesCursorUrlsInsideVarFallback) {
  const LoadResult result =
      LoadImportedSheet("css/theme.css", R"(rect { cursor: var(--cur, url(fallback.png)), auto })");

  ASSERT_THAT(result.sheets, SizeIs(1));
  ASSERT_THAT(result.sheets[0].rules(), SizeIs(1));
  ASSERT_THAT(result.sheets[0].rules()[0].declarations, SizeIs(1));
  std::vector<std::string> urls;
  const auto collect = [&](const auto& self,
                           const std::vector<css::ComponentValue>& values) -> void {
    for (const css::ComponentValue& value : values) {
      if (const auto* url = value.tryGetToken<css::Token::Url>()) {
        urls.push_back(url->value.str());
      } else if (const auto* fn =
                     value.is<css::Function>() ? &value.get<css::Function>() : nullptr) {
        self(self, fn->values);
      }
    }
  };
  collect(collect, result.sheets[0].rules()[0].declarations[0].values);
  EXPECT_THAT(urls, ElementsAre("css/fallback.png"));
}

TEST(StylesheetImportLoader, RebasesCustomPropertyUrlsForCursorVariables) {
  const LoadResult result = LoadImportedSheet(
      "css/theme.css",
      R"(rect { --cur: url(hand.png); --curset: image-set("grab.png" 1x type("image/png")); --local: url(../drawing.svg#g); --label: "keep"; --abs: url(https://cdn.example/a.png); cursor: var(--cur), pointer; })");

  ASSERT_THAT(result.sheets, SizeIs(1));
  ASSERT_THAT(result.sheets[0].rules(), SizeIs(1));
  std::vector<std::string> resolvedUrls;
  std::vector<std::string> preservedStrings;
  const auto collect = [&](const auto& self, const std::vector<css::ComponentValue>& values,
                           bool insideImageSet, bool insideType) -> void {
    for (const css::ComponentValue& value : values) {
      if (const auto* url = value.tryGetToken<css::Token::Url>()) {
        resolvedUrls.push_back(url->value.str());
      } else if (const auto* str = value.tryGetToken<css::Token::String>()) {
        if (insideType || !insideImageSet) {
          preservedStrings.push_back(str->value.str());
        } else {
          resolvedUrls.push_back(str->value.str());
        }
      } else if (const auto* fn =
                     value.is<css::Function>() ? &value.get<css::Function>() : nullptr) {
        if (fn->name.equalsLowercase("type")) {
          self(self, fn->values, false, true);
        } else if (fn->name.equalsLowercase("image-set") ||
                   fn->name.equalsLowercase("-webkit-image-set")) {
          self(self, fn->values, true, false);
        } else {
          self(self, fn->values, false, false);
        }
      }
    }
  };
  for (const css::Declaration& declaration : result.sheets[0].rules()[0].declarations) {
    collect(collect, declaration.values, false, false);
  }

  EXPECT_THAT(resolvedUrls,
              ElementsAre("css/hand.png", "css/grab.png", "#g", "https://cdn.example/a.png"));
  EXPECT_THAT(preservedStrings, ElementsAre("image/png", "keep"));
}

}  // namespace
}  // namespace donner::svg::components
