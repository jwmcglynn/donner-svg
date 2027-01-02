/// @file
/// References that name the document itself through its own URL, with and without a document URL in
/// \ref donner::svg::SVGDocument::Settings.
#include "donner/svg/internal/DocumentUrl.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/renderer/tests/RgbaTestMatchers.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"
#include "donner/svg/resources/UrlReference.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

using testing::ElementsAre;
using testing::IsEmpty;
using testing::Le;

namespace donner::svg {
namespace {

using editor::tests::CompareBitmapToBitmap;
using editor::tests::PixelmatchIdentityParams;
using test::PixelAt;
using test::RgbaEq;

using Files = std::map<std::string, std::string, std::less<>>;

constexpr std::string_view kDocumentUrl = "https://example.test/icons/drawing.svg";

/// Serves \p files under their exact names and records every requested URL.
class RecordingLoader final : public ResourceLoaderInterface {
public:
  RecordingLoader(Files files, std::vector<std::string>& requests)
      : files_(std::move(files)), requests_(requests) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    requests_.emplace_back(url);
    const auto it = files_.find(url);
    if (it == files_.end()) {
      return ResourceLoaderError::NotFound;
    }
    return std::vector<uint8_t>(it->second.begin(), it->second.end());
  }

private:
  Files files_;
  std::vector<std::string>& requests_;
};

std::string Svg(std::string_view body) {
  return R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10">)svg" +
         std::string(body) + "</svg>";
}

/// Replaces each `@` in \p body with \p url.
std::string WithUrl(std::string_view body, std::string_view url) {
  std::string result;
  for (const char c : body) {
    if (c == '@') {
      result += url;
    } else {
      result += c;
    }
  }
  return result;
}

auto IsLime() {
  return RgbaEq(0, 255, 0, 255);
}
auto IsBlue() {
  return RgbaEq(0, 0, 255, 255);
}
auto IsTransparent() {
  return RgbaEq(0, 0, 0, 0);
}

class DocumentUrlTest : public testing::Test {
protected:
  SVGDocument parse(std::string_view body, std::string_view documentUrl,
                    ProcessingMode mode = ProcessingMode::DynamicInteractive) {
    SVGDocument::Settings settings;
    settings.documentUrl = RcString(documentUrl);
    settings.processingMode = mode;
    settings.resourceLoader = std::make_unique<RecordingLoader>(files_, requests_);
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    auto parsed = parser::SVGParser::ParseSVG(Svg(body), warnings, parser::SVGParser::Options(),
                                              std::move(settings));
    EXPECT_THAT(parsed, NoParseError());
    return std::move(parsed).result();
  }

  RendererBitmap render(std::string_view body, std::string_view documentUrl,
                        ProcessingMode mode = ProcessingMode::DynamicInteractive) {
    SVGDocument document = parse(body, documentUrl, mode);
    document.setTime(0.5);
    return RenderDocumentWithActiveBackend(document);
  }

  /// Expects that \p body, with an `@` in place of the document's own URL, renders like the same
  /// body with fragment-only references, without a request. The center is lime only if every
  /// reference resolves.
  void expectSameDocument(std::string_view body, std::string_view reference,
                          std::string_view documentUrl, const std::string& label,
                          ProcessingMode mode = ProcessingMode::DynamicInteractive) {
    SCOPED_TRACE(label);
    const RendererBitmap expected = render(WithUrl(body, ""), documentUrl, mode);
    ASSERT_THAT(PixelAt(expected, 5, 5), IsLime());
    requests_.clear();
    CompareBitmapToBitmap(render(WithUrl(body, reference), documentUrl, mode), expected,
                          "document_url_" + label, PixelmatchIdentityParams());
    EXPECT_THAT(requests_, IsEmpty());
  }

  /// A file that draws blue where the documents of these tests draw lime.
  const std::string kOtherFile = Svg(R"svg(<rect id="b" width="10" height="10" fill="blue"/>)svg");

  Files files_;
  std::vector<std::string> requests_;
};

constexpr std::string_view kUse =
    R"svg(<defs><rect id="b" width="10" height="10" fill="lime"/></defs><use href="@#b"/>)svg";
constexpr std::string_view kFill =
    R"svg(<linearGradient id="g"><stop stop-color="lime"/></linearGradient>
       <rect width="10" height="10" fill="url('@#g')"/>)svg";

struct ReferenceCase {
  const char* name;
  std::string_view body;  //!< Always a string literal.
};

TEST_F(DocumentUrlTest, EveryKindOfReferenceFindsItsElement) {
  constexpr ReferenceCase kCases[] = {
      {"use", kUse},
      {"use_nested",
       R"svg(<defs><rect id="b" width="10" height="10" fill="lime"/><g id="n"><use href="@#b"/></g>
          </defs><use href="@#n"/>)svg"},
      {"use_of_an_ancestor",
       R"svg(<g id="b"><rect width="10" height="10" fill="lime"/><use href="@#b"/></g>)svg"},
      {"use_animated",
       R"svg(<defs><rect id="b" width="10" height="10" fill="lime"/></defs>
          <use href="#none"><set attributeName="href" to="@#b"/></use>)svg"},
      {"fill", kFill},
      {"fill_in_style_sheet",
       R"svg(<style>rect { fill: url("@#g"); }</style>
          <linearGradient id="g"><stop stop-color="lime"/></linearGradient>
          <rect width="10" height="10"/>)svg"},
      {"clip_path",
       R"svg(<clipPath id="c"><rect width="1" height="1"/></clipPath>
          <rect width="10" height="10" fill="lime"/>
          <rect width="10" height="10" fill="red" clip-path="url('@#c')"/>)svg"},
      {"mask",
       R"svg(<mask id="m"><rect width="1" height="1" fill="white"/></mask>
          <rect width="10" height="10" fill="lime"/>
          <rect width="10" height="10" fill="red" mask="url('@#m')"/>)svg"},
      {"second_mask_layer",
       R"svg(<mask id="m"><rect width="1" height="1" fill="white"/></mask>
          <rect width="10" height="10" fill="lime"/>
          <rect width="10" height="10" fill="red" style="mask-image: none, url('@#m')"/>)svg"},
      {"marker",
       R"svg(<marker id="m" markerUnits="userSpaceOnUse" markerWidth="10" markerHeight="10">
            <rect width="10" height="10" fill="lime"/></marker>
          <path d="M0 0H1" marker-start="url('@#m')"/>)svg"},
      {"gradient_template",
       R"svg(<linearGradient id="a"><stop stop-color="lime"/></linearGradient>
          <linearGradient id="g" href="@#a"/><rect width="10" height="10" fill="url(#g)"/>)svg"},
      {"pattern_template",
       R"svg(<pattern id="a" width="10" height="10" patternUnits="userSpaceOnUse">
            <rect width="10" height="10" fill="lime"/></pattern>
          <pattern id="g" href="@#a"/><rect width="10" height="10" fill="url(#g)"/>)svg"},
      {"mpath",
       R"svg(<path id="p" d="M20 0V0.001" fill="none"/>
          <rect x="-20" width="10" height="10" fill="lime">
            <animateMotion dur="1s"><mpath href="@#p"/></animateMotion></rect>)svg"},
      {"animation_target",
       R"svg(<rect id="b" width="10" height="10" fill="red"/>
          <set href="@#b" attributeName="fill" to="lime"/>)svg"},
  };
  for (const ReferenceCase& testCase : kCases) {
    expectSameDocument(testCase.body, "drawing.svg", kDocumentUrl, testCase.name);
  }
}

TEST_F(DocumentUrlTest, FilterReferencesFindTheirElement) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filters are not built into this configuration";
  }
  expectSameDocument(R"svg(<filter id="f"><feFlood flood-color="lime"/></filter>
                        <rect width="10" height="10" fill="red" filter="url('@#f')"/>)svg",
                     "drawing.svg", kDocumentUrl, "filter");
  expectSameDocument(R"svg(<filter id="a"><feFlood flood-color="lime"/></filter>
                        <filter id="f" href="@#a"/>
                        <rect width="10" height="10" fill="red" filter="url(#f)"/>)svg",
                     "drawing.svg", kDocumentUrl, "filter_template");
}

TEST_F(DocumentUrlTest, TextPathFindsItsPath) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kBody =
      R"svg(<path id="p" d="M0 9H10" fill="none"/>
         <text font-size="40" fill="lime">
           <textPath href="@#p" startOffset="-10">MM</textPath></text>)svg";
  const RendererBitmap expected = render(WithUrl(kBody, ""), kDocumentUrl);
  ASSERT_GT(test::CountPixelsWhere(
                expected, [](const std::array<uint8_t, 4>& pixel) { return pixel[3] != 0; }),
            0u);
  CompareBitmapToBitmap(render(WithUrl(kBody, "drawing.svg"), kDocumentUrl), expected,
                        "document_url_text_path", PixelmatchIdentityParams());
  EXPECT_THAT(requests_, IsEmpty());
}

TEST_F(DocumentUrlTest, EverySpellingOfTheUrlNamesTheDocument) {
  struct SpellingCase {
    const char* name;
    std::string_view documentUrl;  //!< Always a string literal.
    std::string_view reference;    //!< Always a string literal.
  };
  constexpr SpellingCase kCases[] = {
      {"current_directory", kDocumentUrl, "./drawing.svg"},
      {"parent_directory", kDocumentUrl, "../icons/drawing.svg"},
      {"absolute_path", kDocumentUrl, "/icons/drawing.svg"},
      {"absolute", kDocumentUrl, kDocumentUrl},
      {"case_of_the_host", kDocumentUrl, "HTTPS://Example.TEST/icons/drawing.svg"},
      {"file_url", "file:///home/user/drawing.svg", "file:///home/user/drawing.svg"},
      {"white_space", kDocumentUrl, " drawing.svg"},
      {"fragment_in_document_url", "https://example.test/icons/drawing.svg#view", "drawing.svg"},
      {"same_query", "https://example.test/drawing.svg?v=1", "drawing.svg?v=1"},
      {"query_only", "https://example.test/drawing.svg?v=1", "?v=1"},
      {"unencoded_reference", "https://example.test/my%20caf%C3%A9.svg", "my caf\xC3\xA9.svg"},
      {"unencoded_document_url", "https://example.test/my caf\xC3\xA9.svg", "my%20caf%C3%A9.svg"},
      {"relative_document_url", "drawing.svg", "./drawing.svg"},
  };
  for (const SpellingCase& testCase : kCases) {
    const std::string name(testCase.name);
    expectSameDocument(kUse, testCase.reference, testCase.documentUrl, name + "_use");
    expectSameDocument(kFill, testCase.reference, testCase.documentUrl, name + "_fill");
  }
}

TEST_F(DocumentUrlTest, OtherDocumentsAreStillLoaded) {
  struct ExternalCase {
    const char* name;
    std::string_view documentUrl;  //!< Always a string literal.
    const char* reference;
  };
  constexpr ExternalCase kCases[] = {
      {"no_document_url", "", "drawing.svg"},
      {"other_name", kDocumentUrl, "other.svg"},
      {"other_case", kDocumentUrl, "Drawing.svg"},
      {"other_directory", kDocumentUrl, "../drawing.svg"},
      {"other_scheme", kDocumentUrl, "http://example.test/icons/drawing.svg"},
      {"other_query", "https://example.test/drawing.svg?v=1", "drawing.svg?v=2"},
      {"no_query", "https://example.test/drawing.svg?v=1", "drawing.svg"},
      {"added_query", kDocumentUrl, "drawing.svg?v=1"},
      {"empty_query", kDocumentUrl, "drawing.svg?"},
      {"relative_document_url", "drawing.svg", kDocumentUrl.data()},
      {"escaped_separator", "https://example.test/a%2Fdrawing.svg", "a/drawing.svg"},
      {"opaque_document_url", "urn:drawing.svg", "drawing.svg"},
  };
  for (const ExternalCase& testCase : kCases) {
    SCOPED_TRACE(testCase.name);
    files_ = {{testCase.reference, kOtherFile}};
    requests_.clear();
    EXPECT_THAT(PixelAt(render(WithUrl(kUse, testCase.reference), testCase.documentUrl), 5, 5),
                IsBlue());
    EXPECT_THAT(requests_, ElementsAre(testCase.reference));

    requests_.clear();
    EXPECT_THAT(PixelAt(render(WithUrl(kFill, testCase.reference), testCase.documentUrl), 5, 5),
                IsTransparent());
    EXPECT_THAT(requests_, ElementsAre(testCase.reference));
  }
}

TEST_F(DocumentUrlTest, SecureModesOnlyReachTheDocumentItself) {
  files_ = {{"other.svg", kOtherFile}, {"drawing.svg?", kOtherFile}};
  for (const ProcessingMode mode : {ProcessingMode::SecureStatic, ProcessingMode::SecureAnimated}) {
    const std::string suffix = mode == ProcessingMode::SecureStatic ? "_static" : "_animated";
    expectSameDocument(kUse, "drawing.svg", kDocumentUrl, "secure_use" + suffix, mode);
    expectSameDocument(kFill, "drawing.svg", kDocumentUrl, "secure_fill" + suffix, mode);
    for (const std::string_view reference : {"other.svg", "drawing.svg?"}) {
      SCOPED_TRACE(std::string(reference) + suffix);
      EXPECT_THAT(PixelAt(render(WithUrl(kUse, reference), kDocumentUrl, mode), 5, 5),
                  IsTransparent());
      EXPECT_THAT(requests_, IsEmpty());
    }
  }
}

// A reference to the whole document would draw the element that holds it.
TEST_F(DocumentUrlTest, UseOfTheWholeDocumentDrawsNothing) {
  files_ = {{"drawing.svg", kOtherFile}};
  EXPECT_THAT(PixelAt(render(R"svg(<use href="drawing.svg"/>)svg", kDocumentUrl), 5, 5),
              IsTransparent());
  EXPECT_THAT(requests_, IsEmpty());
}

// An image is a separate document, also when it is a view of the same file.
TEST_F(DocumentUrlTest, ImageOfTheDocumentIsStillLoaded) {
  files_ = {{"drawing.svg", kOtherFile}};
  EXPECT_THAT(
      PixelAt(render(R"svg(<image href="drawing.svg#b" width="10" height="10"/>)svg", kDocumentUrl),
              5, 5),
      IsBlue());
  EXPECT_THAT(requests_, ElementsAre("drawing.svg"));
}

TEST_F(DocumentUrlTest, LoadedDocumentsHaveTheirOwnUrl) {
  // `drawing.svg#b` in the loaded file is not the element of the document that uses it.
  files_ = {{"lib/icons.svg", Svg(R"svg(<defs>
               <rect id="b" width="10" height="10" fill="lime"/>
               <linearGradient id="g"><stop stop-color="lime"/></linearGradient></defs>
             <g id="fragment"><use href="#b"/></g>
             <g id="name"><use href="icons.svg#b"/></g>
             <g id="url"><use href="https://example.test/icons/lib/icons.svg#b"/></g>
             <g id="host"><use href="../drawing.svg#b"/></g>
             <g id="authored"><use href="lib/icons.svg#b"/></g>
             <rect id="fill" width="10" height="10" fill="url('icons.svg#g')"/>)svg")}};
  const auto centerOfUse = [&](std::string_view id, std::string_view documentUrl) {
    requests_.clear();
    const RendererBitmap bitmap =
        render(R"svg(<defs><rect id="b" width="10" height="10" fill="red"/>
                    <linearGradient id="g"><stop stop-color="red"/></linearGradient></defs>
                  <use href="lib/icons.svg#)svg" +
                   std::string(id) + "\"/>",
               documentUrl);
    EXPECT_THAT(requests_, ElementsAre("lib/icons.svg"));
    return PixelAt(bitmap, 5, 5);
  };
  for (const std::string_view id : {"fragment", "name", "url", "fill"}) {
    SCOPED_TRACE(id);
    EXPECT_THAT(centerOfUse(id, kDocumentUrl), IsLime());
  }
  // These name other documents, which a loaded document may not load.
  EXPECT_THAT(centerOfUse("host", kDocumentUrl), IsTransparent());
  EXPECT_THAT(centerOfUse("authored", kDocumentUrl), IsTransparent());

  // The URL of a loaded document is not known without that of the document that loads it.
  EXPECT_THAT(centerOfUse("fragment", ""), IsLime());
  EXPECT_THAT(centerOfUse("name", ""), IsTransparent());
}

TEST_F(DocumentUrlTest, LoadedImagesHaveTheirOwnUrl) {
  files_ = {{"lib/icon.svg", Svg(R"svg(<view id="v" viewBox="0 0 10 10"/>
             <defs><rect id="b" width="10" height="10" fill="lime"/></defs>
             <use href="icon.svg#b"/>)svg")}};
  for (const std::string_view fragment : {"", "#v"}) {
    SCOPED_TRACE(fragment);
    EXPECT_THAT(PixelAt(render(R"svg(<image width="10" height="10" href="lib/icon.svg)svg" +
                                   std::string(fragment) + "\"/>",
                               kDocumentUrl),
                        5, 5),
                IsLime());
  }
}

// A URL in an imported style sheet is relative to the sheet, and a fragment names the document.
TEST_F(DocumentUrlTest, UrlsInImportedStyleSheetsAreRelativeToTheSheet) {
  struct SheetCase {
    const char* name;
    std::string_view declarations;  //!< Always a string literal.
    bool isDocument;
  };
  constexpr SheetCase kCases[] = {
      {"fragment", "fill: url(#g) blue", true},
      {"parent", "fill: url(../drawing.svg#g) blue", true},
      {"parent_quoted", "fill: url( '../drawing.svg#g' ) blue", true},
      {"absolute", "fill: url(https://example.test/icons/drawing.svg#g) blue", true},
      {"beside_sheet", "fill: url(drawing.svg#g) blue", false},
      {"beside_sheet_quoted", "fill: url('drawing.svg#g') blue", false},
      {"beside_sheet_variable", "--paint: url(drawing.svg#g) blue; fill: var(--paint)", false},
  };
  for (const SheetCase& testCase : kCases) {
    SCOPED_TRACE(testCase.name);
    files_ = {{"css/theme.css", "rect { " + std::string(testCase.declarations) + " }"}};
    requests_.clear();
    const RendererBitmap bitmap = render(R"svg(<style>@import "css/theme.css";</style>
                                            <linearGradient id="g"><stop stop-color="lime"/>
                                            </linearGradient><rect width="10" height="10"/>)svg",
                                         kDocumentUrl);
    if (testCase.isDocument) {
      EXPECT_THAT(PixelAt(bitmap, 5, 5), IsLime());
      EXPECT_THAT(requests_, ElementsAre("css/theme.css"));
    } else {
      EXPECT_THAT(PixelAt(bitmap, 5, 5), IsBlue());
      EXPECT_THAT(requests_, ElementsAre("css/theme.css", "css/drawing.svg"));
    }
  }
}

// Relative URLs have no meaning in a style sheet that is a data: URL.
TEST_F(DocumentUrlTest, RelativeUrlsInDataStyleSheetsNameNothing) {
  const auto center = [&](std::string_view url) {
    return PixelAt(
        render(R"svg(<style>@import "data:text/css,rect{fill:url()svg" + std::string(url) +
                   R"svg(%23g) blue}";</style>
                        <linearGradient id="g"><stop stop-color="lime"/></linearGradient>
                        <rect width="10" height="10"/>)svg",
               kDocumentUrl),
        5, 5);
  };
  EXPECT_THAT(center(""), IsLime());
  EXPECT_THAT(center(kDocumentUrl), IsLime());
  EXPECT_THAT(center("drawing.svg"), IsBlue());
  EXPECT_THAT(requests_, IsEmpty());
}

TEST_F(DocumentUrlTest, DomChangesFollowReferencesToTheDocument) {
  SVGDocument document = parse(
      R"svg(<linearGradient id="g"><stop stop-color="red"/></linearGradient>
         <linearGradient id="h"><stop stop-color="lime"/></linearGradient>
         <rect width="10" height="10" fill="url('drawing.svg#g')"/>)svg",
      kDocumentUrl);
  EXPECT_THAT(PixelAt(RenderDocumentWithActiveBackend(document), 5, 5), RgbaEq(255, 0, 0, 255));
  SVGElement red = document.querySelector("#g").value();
  SVGElement lime = document.querySelector("#h").value();
  EXPECT_THAT(red.setAttribute("id", "x"), Succeeds());
  EXPECT_THAT(lime.setAttribute("id", "g"), Succeeds());
  EXPECT_THAT(PixelAt(RenderDocumentWithActiveBackend(document), 5, 5), IsLime());
}

// A document can have tens of thousands of references, and its URL can be long. Comparing a
// reference must only read the end of the URL, which the reference can change.
TEST_F(DocumentUrlTest, ReferencesDoNotReadTheWholeDocumentUrl) {
  constexpr int kElements = 500;
  const auto repeat = [](int count, const auto& text) {
    std::string result;
    for (int i = 0; i < count; ++i) {
      result += text(i);
    }
    return result;
  };
  const std::string documentUrl =
      "https://example.test/" + repeat(100, [](int) { return "folder/"; }) + "drawing.svg";
  const auto expectShortReads = [&](const std::string& label, const std::string& fill,
                                    const auto& rect, const auto& isExpectedColor) {
    SCOPED_TRACE(label);
    const std::string body = R"svg(<linearGradient id="g"><stop stop-color="lime"/></linearGradient>
                                   <g fill=")svg" +
                             fill + "\">" + repeat(kElements, rect) + "</g>";
    const std::uint64_t before = BaseUrlBytesReadForTesting();
    const RendererBitmap bitmap = render(body, documentUrl);
    EXPECT_THAT(BaseUrlBytesReadForTesting() - before, Le(kElements * documentUrl.size() / 4));
    EXPECT_THAT(PixelAt(bitmap, 5, 5), isExpectedColor);
  };
  const auto inherits = [](int) { return std::string(R"svg(<rect width="10" height="10"/>)svg"); };
  const std::string otherFolders = repeat(300, [](int) { return "x/"; });
  const std::string sameFolder = repeat(300, [](int) { return "./"; });
  expectShortReads("inherited, other name", "url(other.svg#g) blue", inherits, IsBlue());
  expectShortReads("inherited, other folder", "url(" + otherFolders + "drawing.svg#g) blue",
                   inherits, IsBlue());
  expectShortReads("inherited, document", "url(" + sameFolder + "drawing.svg#g) blue", inherits,
                   IsLime());
  expectShortReads(
      "different", "none",
      [](int i) {
        return R"svg(<rect width="10" height="10" fill="url(other)svg" + std::to_string(i) +
               R"svg(.svg#g) blue"/>)svg";
      },
      IsBlue());
}

TEST_F(DocumentUrlTest, UseCanChangeBetweenTheDocumentAndAnother) {
  files_ = {{"other.svg", kOtherFile}};
  SVGDocument document = parse(R"svg(<defs><rect id="b" width="10" height="10" fill="lime"/></defs>
                                  <use id="u" href="other.svg#b"/>)svg",
                               kDocumentUrl);
  SVGElement use = document.querySelector("#u").value();
  EXPECT_THAT(PixelAt(RenderDocumentWithActiveBackend(document), 5, 5), IsBlue());
  EXPECT_THAT(use.setAttribute("href", "drawing.svg#b"), Succeeds());
  EXPECT_THAT(PixelAt(RenderDocumentWithActiveBackend(document), 5, 5), IsLime());
  EXPECT_THAT(use.setAttribute("href", "other.svg#b"), Succeeds());
  EXPECT_THAT(PixelAt(RenderDocumentWithActiveBackend(document), 5, 5), IsBlue());
  EXPECT_THAT(requests_, ElementsAre("other.svg"));
}

TEST_F(DocumentUrlTest, UrlOfAnOpenDocumentCanChange) {
  files_ = {{"other.svg", kOtherFile}};
  SVGDocument document = parse(
      R"svg(<defs><rect id="b" width="10" height="2" fill="lime"/>
           <linearGradient id="g"><stop stop-color="lime"/></linearGradient>
           <linearGradient id="t" href="other.svg#g"/></defs>
         <use href="other.svg#b"/>
         <rect y="2" width="10" height="2" fill="url('other.svg#g')"/>
         <rect y="4" width="10" height="2" fill="url(#t)"/>
         <rect id="r" y="6" width="10" height="2" fill="red"/>
         <set href="other.svg#r" attributeName="fill" to="lime"/>)svg",
      "drawing.svg");
  document.setTime(0.5);
  const RendererBitmap before = RenderDocumentWithActiveBackend(document);
  EXPECT_THAT(PixelAt(before, 5, 1), IsBlue());
  EXPECT_THAT(PixelAt(before, 5, 7), RgbaEq(255, 0, 0, 255));
  EXPECT_FALSE(internal::SetDocumentUrl(document, "./drawing.svg"));

  EXPECT_TRUE(internal::SetDocumentUrl(document, "other.svg"));
  const RendererBitmap own = RenderDocumentWithActiveBackend(document);
  EXPECT_THAT(PixelAt(own, 5, 1), IsLime()) << "use";
  EXPECT_THAT(PixelAt(own, 5, 3), IsLime()) << "fill";
  EXPECT_THAT(PixelAt(own, 5, 5), IsLime()) << "gradient template";
  EXPECT_THAT(PixelAt(own, 5, 7), IsLime()) << "animation target";

  EXPECT_TRUE(internal::SetDocumentUrl(document, "drawing.svg"));
  CompareBitmapToBitmap(RenderDocumentWithActiveBackend(document), before, "document_url_restored",
                        PixelmatchIdentityParams());
}

// Whether a `url()` in an imported style sheet names the document is decided again when the URL of
// the document changes.
TEST_F(DocumentUrlTest, ImportedStyleSheetsFollowTheUrlOfAnOpenDocument) {
  constexpr std::string_view kMovedUrl = "https://example.test/icons/moved.svg";
  constexpr std::string_view kDrawing = R"svg(
      <linearGradient id="g"><stop stop-color="lime"/></linearGradient>
      <rect id="old" width="10" height="3"/>
      <rect id="new" y="3" width="10" height="3"/>
      <rect id="beside" y="6" width="10" height="4"/>)svg";
  files_ = {{"css/theme.css", R"css(@import "more/old.css";
                #new { fill: url(../moved.svg#g) blue }
                #beside { fill: url(moved.svg#g) blue })css"},
            {"css/more/old.css", "#old { fill: url(../../drawing.svg#g) blue }"}};
  // A data: sheet needs no loader. It can only name the document through a URL with a scheme.
  const std::string dataImport = "@import \"data:text/css,%23old{fill:url(" +
                                 std::string(kDocumentUrl) + "%23g) blue}%23new{fill:url(" +
                                 std::string(kMovedUrl) +
                                 "%23g) blue}%23beside{fill:url(moved.svg%23g) blue}\";";
  struct ImportCase {
    const char* name;
    std::string import;
    ProcessingMode mode;
    std::vector<std::string> requests;
  };
  const ImportCase kCases[] = {
      {"file",
       R"css(@import "css/theme.css";)css",
       ProcessingMode::DynamicInteractive,
       {"css/theme.css", "css/more/old.css", "moved.svg", "css/moved.svg", "drawing.svg"}},
      {"data",
       dataImport,
       ProcessingMode::DynamicInteractive,
       {std::string(kMovedUrl), std::string(kDocumentUrl)}},
      {"secure",
       R"css(@import "css/theme.css";)css" + dataImport,
       ProcessingMode::SecureStatic,
       {}},
  };
  for (const ImportCase& test : kCases) {
    SCOPED_TRACE(test.name);
    requests_.clear();
    SVGDocument document = parse("<style>" + test.import + "</style>" + std::string(kDrawing),
                                 kDocumentUrl, test.mode);
    const RendererBitmap before = RenderDocumentWithActiveBackend(document);
    EXPECT_THAT(PixelAt(before, 5, 1), IsLime());
    EXPECT_THAT(PixelAt(before, 5, 4), IsBlue());
    EXPECT_THAT(PixelAt(before, 5, 8), IsBlue());

    EXPECT_TRUE(internal::SetDocumentUrl(document, kMovedUrl));
    const RendererBitmap moved = RenderDocumentWithActiveBackend(document);
    EXPECT_THAT(PixelAt(moved, 5, 1), IsBlue()) << "local to external";
    EXPECT_THAT(PixelAt(moved, 5, 4), IsLime()) << "external to local";
    EXPECT_THAT(PixelAt(moved, 5, 8), IsBlue()) << "local only for the text of the reference";

    EXPECT_TRUE(internal::SetDocumentUrl(document, kDocumentUrl));
    CompareBitmapToBitmap(RenderDocumentWithActiveBackend(document), before,
                          std::string("document_url_import_restored_") + test.name,
                          PixelmatchIdentityParams());
    EXPECT_EQ(requests_, test.requests) << "each file is loaded once";
  }
}

TEST_F(DocumentUrlTest, TextPathFollowsTheUrlOfAnOpenDocument) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kBody =
      R"svg(<path id="p" d="M0 9H10" fill="none"/>
         <text font-size="40" fill="lime">
           <textPath href="@#p" startOffset="-10">MM</textPath></text>)svg";
  const auto countDrawn = [](const RendererBitmap& bitmap) {
    return test::CountPixelsWhere(
        bitmap, [](const std::array<uint8_t, 4>& pixel) { return pixel[3] != 0; });
  };
  const RendererBitmap expected = render(WithUrl(kBody, ""), "drawing.svg");
  ASSERT_GT(countDrawn(expected), 0u);

  SVGDocument document = parse(WithUrl(kBody, "other.svg"), "drawing.svg");
  EXPECT_EQ(countDrawn(RenderDocumentWithActiveBackend(document)), 0u);
  EXPECT_TRUE(internal::SetDocumentUrl(document, "other.svg"));
  CompareBitmapToBitmap(RenderDocumentWithActiveBackend(document), expected,
                        "document_url_text_path_changed", PixelmatchIdentityParams());
  EXPECT_TRUE(internal::SetDocumentUrl(document, "drawing.svg"));
  EXPECT_EQ(countDrawn(RenderDocumentWithActiveBackend(document)), 0u);
}

}  // namespace
}  // namespace donner::svg
