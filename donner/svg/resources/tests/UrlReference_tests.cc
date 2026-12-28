#include "donner/svg/resources/UrlReference.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace donner::svg {
namespace {

using testing::Eq;
using testing::Optional;

std::optional<std::string> Resolve(std::string_view base, std::string_view reference) {
  return ResolveUrlReference(base, reference);
}

TEST(UrlReference, EmptyBaseKeepsReferenceRelativeToTheDocument) {
  EXPECT_EQ(Resolve("", "../../../resources/green.css"), "../../../resources/green.css");
  EXPECT_EQ(Resolve("", "theme.css"), "theme.css");
  EXPECT_EQ(Resolve("", "./a/../theme.css"), "theme.css");
  EXPECT_EQ(Resolve("", "https://example.test/a/./b/../c.css"), "https://example.test/a/c.css");
}

TEST(UrlReference, SurroundingWhiteSpaceIsDropped) {
  EXPECT_THAT(Resolve("styles/main.css", " theme.css\n"), Optional(Eq("styles/theme.css")));
  EXPECT_THAT(Resolve("styles/main.css", " data:text/css,a "), Optional(Eq("data:text/css,a")));
}

TEST(UrlReference, RelativePathMergesWithRelativeBaseDirectory) {
  EXPECT_EQ(Resolve("styles/main.css", "theme.css"), "styles/theme.css");
  EXPECT_EQ(Resolve("styles/main.css", "./nested/theme.css"), "styles/nested/theme.css");
  EXPECT_EQ(Resolve("styles/main.css", "../theme.css"), "theme.css");
  EXPECT_EQ(Resolve("main.css", "theme.css"), "theme.css");
}

TEST(UrlReference, LeadingParentSegmentsOfARelativeBaseArePreserved) {
  // The base is itself relative to the document, so unmatched ".." segments still have meaning
  // for the caller's resource loader and must not be dropped.
  EXPECT_EQ(Resolve("../../../resources/green.css", "blue.css"), "../../../resources/blue.css");
  EXPECT_EQ(Resolve("../../../resources/green.css", "../../up.css"), "../../../../up.css");
  EXPECT_EQ(Resolve("../a.css", "../../b.css"), "../../../b.css");
}

TEST(UrlReference, AbsolutePathReferencesReplaceThePath) {
  EXPECT_EQ(Resolve("styles/main.css", "/root.css"), "/root.css");
  EXPECT_EQ(Resolve("https://example.test/a/b/main.css", "/root.css"),
            "https://example.test/root.css");
  EXPECT_EQ(Resolve("/a/b.css", "/../../c.css"), "/c.css");
}

TEST(UrlReference, HierarchicalBasesFollowRfc3986) {
  constexpr std::string_view base = "https://example.test/a/b/main.css?q=1#frag";
  EXPECT_EQ(Resolve(base, "theme.css"), "https://example.test/a/b/theme.css");
  EXPECT_EQ(Resolve(base, "../theme.css"), "https://example.test/a/theme.css");
  EXPECT_EQ(Resolve(base, "../../../../theme.css"), "https://example.test/theme.css");
  EXPECT_EQ(Resolve(base, "theme.css?v=2"), "https://example.test/a/b/theme.css?v=2");
  EXPECT_EQ(Resolve(base, "?v=2"), "https://example.test/a/b/main.css?v=2");
  EXPECT_EQ(Resolve(base, "#other"), "https://example.test/a/b/main.css?q=1#other");
  EXPECT_EQ(Resolve(base, "//cdn.example.test/x/../y.css"), "https://cdn.example.test/y.css");
  EXPECT_EQ(Resolve("https://example.test", "theme.css"), "https://example.test/theme.css");
}

TEST(UrlReference, AbsoluteReferencesIgnoreTheBase) {
  EXPECT_EQ(Resolve("styles/main.css", "https://example.test/theme.css"),
            "https://example.test/theme.css");
  EXPECT_EQ(Resolve("data:text/css,a{}", "data:text/css,b{}"), "data:text/css,b{}");
  EXPECT_EQ(Resolve("https://example.test/main.css", "file:///etc/theme.css"),
            "file:///etc/theme.css");
}

TEST(UrlReference, OpaqueReferencesAreKeptVerbatim) {
  constexpr std::string_view dataUrl = "data:text/css,a/../b/./c?d#e";
  EXPECT_EQ(Resolve("", dataUrl), dataUrl);
  EXPECT_EQ(Resolve("styles/main.css", dataUrl), dataUrl);
  EXPECT_EQ(Resolve("data:text/css,x", dataUrl), dataUrl);
}

TEST(UrlReference, RelativeReferencesAgainstOpaqueBasesAreUnresolvable) {
  EXPECT_EQ(Resolve("data:text/css,a{}", "theme.css"), std::nullopt);
  EXPECT_EQ(Resolve("data:text/css,a{}", "/theme.css"), std::nullopt);
  EXPECT_EQ(Resolve("mailto:someone", "theme.css"), std::nullopt);
}

TEST(UrlReference, DotSegmentsCannotEscapeAnAbsoluteRoot) {
  EXPECT_EQ(Resolve("/a/main.css", "../../../../etc/passwd"), "/etc/passwd");
  EXPECT_EQ(Resolve("https://example.test/main.css", "../../x.css"), "https://example.test/x.css");
}

TEST(UrlReference, NormalizationNeverChangesHowTheResultParses) {
  // Removing "./" must not turn a path segment into a scheme, nor "/." into an authority.
  EXPECT_EQ(Resolve("", "./a:b.css"), "./a:b.css");
  EXPECT_EQ(Resolve("x/main.css", "../a:b.css"), "./a:b.css");
  EXPECT_EQ(Resolve("", "/.//host/x.css"), "/.//host/x.css");
  // A relative path keeps a leading empty segment relative instead of becoming root-absolute.
  EXPECT_EQ(Resolve("", ".//x.css"), ".//x.css");
  EXPECT_EQ(Resolve("", "a/..//b"), ".//b");
  EXPECT_EQ(Resolve("https://example.test/a/b.css", "/.//x.css"), "https://example.test//x.css");
}

TEST(UrlReference, ResolvingAResultAgainChangesNothing) {
  EXPECT_THAT(Resolve(" a/main.css ", ""), Optional(Eq("a/main.css")));
  EXPECT_THAT(Resolve(" a/ma\nin.css ", "b.css"), Optional(Eq("a/b.css")));
  // A space that only normalization moves to an end of the URL stays a part of it.
  EXPECT_THAT(Resolve("", "./ a.css"), Optional(Eq("./ a.css")));
  EXPECT_THAT(Resolve("x/main.css", "../ a.css"), Optional(Eq("./ a.css")));
  EXPECT_THAT(Resolve("a.css #frag", ""), Optional(Eq("a.css%20")));
  EXPECT_THAT(Resolve("a.css?q #frag", "#other"), Optional(Eq("a.css?q%20#other")));
  EXPECT_THAT(Resolve("./ #frag", ""), Optional(Eq("%20")));
  // The payload of a hierarchical data URL keeps its bytes.
  EXPECT_THAT(Resolve("data:/a\tb/main.css", "c.css"), Optional(Eq("data:/a\tb/c.css")));

  for (const std::string_view url :
       {"a/main.css", "./ a.css", "a.css%20", "a.css?q%20#other", "data:/a\tb/c.css"}) {
    EXPECT_THAT(Resolve("", url), Optional(url));
  }
}

TEST(DocumentUrl, HasNoFragmentAndIsPercentEncoded) {
  EXPECT_EQ(ResolveDocumentUrl("", ""), "");
  EXPECT_EQ(ResolveDocumentUrl("", " ./a.svg#b "), "a.svg");
  EXPECT_EQ(ResolveDocumentUrl("", "https://example.test/x/../a b.svg#c"),
            "https://example.test/a%20b.svg");
  EXPECT_EQ(ResolveDocumentUrl("", "\xC3\xA9\x7F\"<>^`{}|'.svg"),
            "%C3%A9%7F%22%3C%3E%5E%60%7B%7D|'.svg");
  EXPECT_EQ(ResolveDocumentUrl("", "a.svg?\xC3\xA9 \"<>^`{}?"), "a.svg?%C3%A9%20%22%3C%3E^`{}?");
  // Existing escapes stay, also of characters that need none.
  EXPECT_EQ(ResolveDocumentUrl("", "%41%2f%.svg"), "%41%2f%.svg");
  EXPECT_EQ(ResolveDocumentUrl("a/b.svg?q", "#c"), "a/b.svg?q");
  EXPECT_EQ(ResolveDocumentUrl("a/b.svg?q", "lib/c.svg"), "a/lib/c.svg");
  EXPECT_EQ(ResolveDocumentUrl("urn:a", "b.svg"), "");
  // Only a scheme and a host have no case.
  EXPECT_EQ(ResolveDocumentUrl("", "HTTPS://User@Example.TEST:8080/A.svg?Q"),
            "https://User@example.test:8080/A.svg?Q");
  EXPECT_EQ(ResolveDocumentUrl("", "FILE:///C:/A.svg"), "file:///C:/A.svg");

  for (const std::string_view url : {"./ a.svg", "a.svg #b", "a?b c", "//host/a b", "urn:a b"}) {
    const std::string once = ResolveDocumentUrl("", url);
    EXPECT_EQ(ResolveDocumentUrl("", once), once);
  }
}

TEST(DocumentUrl, SameDocumentComparesEverythingButTheFragment) {
  constexpr std::string_view documentUrl = "https://example.test/icons/a%20b.svg";
  for (const std::string_view reference :
       {"", "#c", "a%20b.svg", "a b.svg#c", "./a%20b.svg", "../icons/a%20b.svg#c",
        "/icons/a%20b.svg", "//example.test/icons/a%20b.svg",
        "https://example.test/icons/a%20b.svg#c", "HTTPS://Example.TEST/icons/a%20b.svg#c",
        "//EXAMPLE.test/icons/a%20b.svg"}) {
    EXPECT_TRUE(IsSameDocumentUrl(documentUrl, reference)) << reference;
  }
  for (const std::string_view reference :
       {"a%20b.svg?", "a%20b.svg?c", "A%20b.svg", "a%2520b.svg", "a+b.svg", "../a%20b.svg",
        "a%20b.svg/", "http://example.test/icons/a%20b.svg", "https://example.test/Icons/a%20b.svg",
        "https://example.test:443/icons/a%20b.svg", "data:image/svg+xml,"}) {
    EXPECT_FALSE(IsSameDocumentUrl(documentUrl, reference)) << reference;
  }
  EXPECT_FALSE(IsSameDocumentUrl("", ""));
  EXPECT_FALSE(IsSameDocumentUrl("", "a.svg"));
}

TEST(DocumentUrl, LongReferencesAreNotCompared) {
  const std::string name(kMaximumDocumentReferenceBytes, 'a');
  EXPECT_TRUE(IsSameDocumentUrl(name, name));
  EXPECT_FALSE(IsSameDocumentUrl(name, name + "#"));
}

// Each reference in a document is compared with its URL, so a long URL must not cost anything.
TEST(DocumentUrl, LongDocumentUrlsAreNotRead) {
  const std::string padding(kMaximumDocumentReferenceBytes, 'a');
  for (const std::string& documentUrl :
       {"data:image/svg+xml," + padding, "https://example.test/drawing.svg?" + padding}) {
    SCOPED_TRACE(documentUrl.substr(0, 20));
    const std::uint64_t before = BaseUrlBytesReadForTesting();
    EXPECT_FALSE(IsSameDocumentUrl(documentUrl, "other.svg#a"));
    EXPECT_EQ(BaseUrlBytesReadForTesting() - before, 0u);
  }
}

TEST(DocumentUrl, FileUrlKeepsTheMeaningOfThePath) {
  EXPECT_EQ(FileUrlFromPath("/home/user/drawing.svg"), "file:///home/user/drawing.svg");
  EXPECT_EQ(FileUrlFromPath("/a b/50%20?#1.svg "), "file:///a%20b/50%2520%3F%231.svg%20");
  EXPECT_EQ(FileUrlFromPath("/\xC3\xA9.svg"), "file:///%C3%A9.svg");
  EXPECT_EQ(FileUrlFromPath("C:/drawing.svg"), "file:///C:/drawing.svg");
  const std::string url = FileUrlFromPath("/a b/50%20?#1.svg ");
  EXPECT_EQ(ResolveDocumentUrl("", url), url);
}

TEST(DocumentUrl, FileNameWithoutADirectoryIsARelativeUrl) {
  const std::string url = UrlFromFileName("50%20?#1 a.svg");
  EXPECT_EQ(url, "50%2520%3F%231%20a.svg");
  EXPECT_EQ(ResolveDocumentUrl("", url), url);
  EXPECT_TRUE(IsSameDocumentUrl(url, "50%2520%3F%231 a.svg#b"));
  EXPECT_FALSE(IsSameDocumentUrl(url, "../50%2520%3F%231%20a.svg#b"));

  // `a:b.svg` alone is a URL with the scheme `a`.
  const std::string urlWithColon = UrlFromFileName("a:b.svg");
  EXPECT_EQ(urlWithColon, "./a:b.svg");
  EXPECT_EQ(ResolveDocumentUrl("", urlWithColon), urlWithColon);
  EXPECT_TRUE(IsSameDocumentUrl(urlWithColon, "./a:b.svg#c"));
  EXPECT_FALSE(IsSameDocumentUrl(urlWithColon, "a:b.svg#c"));
}

TEST(UrlReference, TrailingDotSegmentsKeepADirectory) {
  EXPECT_EQ(Resolve("a/b/main.css", "."), "a/b/");
  EXPECT_EQ(Resolve("a/b/main.css", ".."), "a/");
  EXPECT_EQ(Resolve("a/b/main.css", "c/."), "a/b/c/");
}

}  // namespace
}  // namespace donner::svg
