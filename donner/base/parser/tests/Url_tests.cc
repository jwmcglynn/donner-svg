#include "donner/base/parser/Url.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>

namespace donner::parser {

namespace {

using testing::Eq;
using testing::Optional;

/// Parse \p input and write it again. An empty \p base stands for none.
std::optional<std::string> Resolve(std::string_view input, std::string_view base = "") {
  const std::optional<Url> baseUrl = base.empty() ? std::nullopt : Url::Parse(base);
  EXPECT_TRUE(base.empty() || baseUrl) << base;
  const std::optional<Url> url = Url::Parse(input, baseUrl ? &*baseUrl : nullptr);
  return url ? std::make_optional(url->href()) : std::nullopt;
}

struct ParseCase {
  std::string_view input;
  std::string_view base;
  std::optional<std::string_view> expected;
};

class UrlParseTest : public testing::TestWithParam<ParseCase> {};

TEST_P(UrlParseTest, GivesHref) {
  const ParseCase& param = GetParam();
  const std::optional<std::string> result = Resolve(param.input, param.base);
  if (!param.expected) {
    EXPECT_THAT(result, Eq(std::nullopt)) << param.input;
    return;
  }
  EXPECT_THAT(result, Optional(Eq(*param.expected))) << param.input;
  EXPECT_THAT(Resolve(*param.expected), Optional(Eq(*param.expected)));
}

constexpr std::string_view kBase = "http://user:pass@h:81/a/b?q#f";

INSTANTIATE_TEST_SUITE_P(
    Relative, UrlParseTest,
    testing::Values(
        ParseCase{"c", kBase, "http://user:pass@h:81/a/c"},
        ParseCase{"", kBase, "http://user:pass@h:81/a/b?q"},
        ParseCase{"#g", kBase, "http://user:pass@h:81/a/b?q#g"},
        ParseCase{"?r", kBase, "http://user:pass@h:81/a/b?r"},
        ParseCase{"/c/", kBase, "http://user:pass@h:81/c/"},
        ParseCase{"\\c\\d", kBase, "http://user:pass@h:81/c/d"},
        ParseCase{"//i/c", kBase, "http://i/c"}, ParseCase{"///i/c", kBase, "http://i/c"},
        ParseCase{"http:c", kBase, "http://user:pass@h:81/a/c"},
        ParseCase{"https:c", kBase, "https://c/"},
        ParseCase{"../../../c/./d/..", kBase, "http://user:pass@h:81/c/"},
        ParseCase{"%2e%2E/c", kBase, "http://user:pass@h:81/c"}, ParseCase{"c", "", std::nullopt},
        ParseCase{"c", "about:blank", std::nullopt}, ParseCase{"", "about:blank", std::nullopt},
        ParseCase{"#g", "about:blank", "about:blank#g"},
        ParseCase{"c", "foo://h/a/b", "foo://h/a/c"},
        ParseCase{"\\c", "foo://h/a/b", "foo://h/a/\\c"}, ParseCase{"c", "foo:/a/b", "foo:/a/c"}));

INSTANTIATE_TEST_SUITE_P(
    Text, UrlParseTest,
    testing::Values(ParseCase{" \t\x01HTTP://H/A\n/B ", "", "http://h/A/B"},
                    ParseCase{"http://h", "", "http://h/"},
                    ParseCase{"http:\\\\h\\a", "", "http://h/a"},
                    ParseCase{"http:h", "", "http://h/"},
                    ParseCase{"http://h/a b\xC3\xA9|^{}`\"<>", "",
                              "http://h/a%20b%C3%A9|%5E%7B%7D%60%22%3C%3E"},
                    ParseCase{"http://h/%zz%41", "", "http://h/%zz%41"},
                    ParseCase{"http://h/?a'b`c d", "", "http://h/?a%27b`c%20d"},
                    ParseCase{"foo://h/?a'b", "", "foo://h/?a'b"},
                    ParseCase{"http://h/#a'b`c d", "", "http://h/#a'b%60c%20d"},
                    ParseCase{"http://h/?#", "", "http://h/?#"},
                    ParseCase{"data:a/../b c ?d #e", "", "data:a/../b c%20?d%20#e"},
                    ParseCase{"foo:/a/../b", "", "foo:/b"}, ParseCase{"foo:/.//b", "", "foo:/.//b"},
                    ParseCase{"foo:/a/..//b", "", "foo:/.//b"}, ParseCase{"foo://", "", "foo://"},
                    ParseCase{"1a:b", "", std::nullopt}, ParseCase{"", "", std::nullopt}));

INSTANTIATE_TEST_SUITE_P(
    Authority, UrlParseTest,
    testing::Values(
        ParseCase{"http://h:80/", "", "http://h/"}, ParseCase{"http://h:/", "", "http://h/"},
        ParseCase{"http://h:00081/", "", "http://h:81/"},
        ParseCase{"http://h:65535/", "", "http://h:65535/"},
        ParseCase{"http://h:65536/", "", std::nullopt},
        ParseCase{"http://h:99999999999999999999/", "", std::nullopt},
        ParseCase{"http://h:8a/", "", std::nullopt}, ParseCase{"http://:80/", "", std::nullopt},
        ParseCase{"http://a@b:c@h/", "", "http://a%40b:c@h/"},
        ParseCase{"http://:p@h/", "", "http://:p@h/"}, ParseCase{"http://a:@h/", "", "http://a@h/"},
        ParseCase{"http://@/", "", std::nullopt}, ParseCase{"http:///", "", std::nullopt},
        ParseCase{"foo://a b/", "", std::nullopt},
        ParseCase{"foo://A%zz\xC3\xA9/", "", "foo://A%zz%C3%A9/"}));

INSTANTIATE_TEST_SUITE_P(
    Domain, UrlParseTest,
    testing::Values(
        ParseCase{"http://EX%41mple.COM/", "", "http://example.com/"},
        ParseCase{"http://xn--bcher-kva.example/", "", "http://xn--bcher-kva.example/"},
        ParseCase{"http://b\xC3\xBC.example/", "", std::nullopt},
        ParseCase{"http://b%C3%BC.example/", "", std::nullopt},
        ParseCase{"http://a%00b/", "", std::nullopt}, ParseCase{"http://a%2Fb/", "", std::nullopt},
        ParseCase{"http://a%b/", "", std::nullopt}, ParseCase{"http://a b/", "", std::nullopt},
        ParseCase{"http://a.b./", "", "http://a.b./"}, ParseCase{"http://./", "", "http://./"}));

INSTANTIATE_TEST_SUITE_P(
    Ipv4, UrlParseTest,
    testing::Values(ParseCase{"http://192.0x00000201", "", "http://192.0.2.1/"},
                    ParseCase{"http://0300.0.0x2F0.", "", "http://192.0.2.240/"},
                    ParseCase{"http://4294967295", "", "http://255.255.255.255/"},
                    ParseCase{"http://4294967296", "", std::nullopt},
                    ParseCase{"http://1.16777215", "", "http://1.255.255.255/"},
                    ParseCase{"http://1.16777216", "", std::nullopt},
                    ParseCase{"http://1.2.3.256", "", std::nullopt},
                    ParseCase{"http://256.1", "", std::nullopt},
                    ParseCase{"http://1.2.3.4.5", "", std::nullopt},
                    ParseCase{"http://1..2", "", std::nullopt},
                    ParseCase{"http://0x", "", "http://0.0.0.0/"},
                    ParseCase{"http://09", "", std::nullopt},
                    ParseCase{"http://a.09", "", std::nullopt},
                    ParseCase{"http://1.2.3.4a", "", "http://1.2.3.4a/"},
                    ParseCase{"http://99999999999999999999999999", "", std::nullopt},
                    ParseCase{"foo://1.2", "", "foo://1.2"}));

INSTANTIATE_TEST_SUITE_P(
    Ipv6, UrlParseTest,
    testing::Values(
        ParseCase{"http://[1:2:3:4:5:6:7:8]", "", "http://[1:2:3:4:5:6:7:8]/"},
        ParseCase{"http://[::]:81", "", "http://[::]:81/"},
        ParseCase{"http://[::1]", "", "http://[::1]/"},
        ParseCase{"http://[1::]", "", "http://[1::]/"},
        ParseCase{"http://[1:0:0:2:0:0:0:3]", "", "http://[1:0:0:2::3]/"},
        ParseCase{"http://[1:0:0:2:3:0:0:4]", "", "http://[1::2:3:0:0:4]/"},
        ParseCase{"http://[1:0:2:3:4:5:6:7]", "", "http://[1:0:2:3:4:5:6:7]/"},
        ParseCase{"http://[00AB::C0D]", "", "http://[ab::c0d]/"},
        ParseCase{"http://[::1.2.3.4]", "", "http://[::102:304]/"},
        ParseCase{"foo://[::1]", "", "foo://[::1]"},
        ParseCase{"http://[1:2:3:4:5:6::1.2.3.4]", "", std::nullopt},
        ParseCase{"http://[1:2:3:4:5:6:7:1.2.3.4]", "", std::nullopt},
        ParseCase{"http://[::1.2.3]", "", std::nullopt},
        ParseCase{"http://[::1.2.3.4.5]", "", std::nullopt},
        ParseCase{"http://[::1.2.3.04]", "", std::nullopt},
        ParseCase{"http://[::1.2.3.256]", "", std::nullopt},
        ParseCase{"http://[::.1.2.3]", "", std::nullopt},
        ParseCase{"http://[1:2:3:4:5:6:7]", "", std::nullopt},
        ParseCase{"http://[1:2:3:4:5:6:7:8:9]", "", std::nullopt},
        ParseCase{"http://[1:2:3:4:5:6:7:]", "", std::nullopt},
        ParseCase{"http://[1:2:3:4:5:6:7:8::]", "", std::nullopt},
        ParseCase{"http://[:1]", "", std::nullopt}, ParseCase{"http://[1::2::3]", "", std::nullopt},
        ParseCase{"http://[:::1]", "", std::nullopt},
        ParseCase{"http://[12345::]", "", std::nullopt},
        ParseCase{"http://[g::]", "", std::nullopt}, ParseCase{"http://[]", "", std::nullopt},
        ParseCase{"http://[::1", "", std::nullopt}, ParseCase{"http://[::1]a", "", std::nullopt}));

INSTANTIATE_TEST_SUITE_P(File, UrlParseTest,
                         testing::Values(ParseCase{"file:a", "", "file:///a"},
                                         ParseCase{"file:/a", "", "file:///a"},
                                         ParseCase{"file://H/a", "", "file://h/a"},
                                         ParseCase{"file://localhost/a", "", "file:///a"},
                                         ParseCase{"file://h:1/a", "", std::nullopt},
                                         ParseCase{"file://u@h/a", "", std::nullopt},
                                         ParseCase{"file:///C|/a/../..", "", "file:///C:/"},
                                         ParseCase{"file://C|/a", "", "file:///C:/a"},
                                         ParseCase{"b", "file:///C:/a", "file:///C:/b"},
                                         ParseCase{"/b", "file:///C:/a", "file:///C:/b"},
                                         ParseCase{"/b", "file://h/a", "file://h/b"},
                                         ParseCase{"D:/b", "file:///C:/a", "d:/b"},
                                         ParseCase{"D|/b", "file:///C:/a", "file:///D:/b"},
                                         ParseCase{"//h/b", "file:///C:/a", "file://h/b"},
                                         ParseCase{"", "file:///a?q#f", "file:///a?q"},
                                         ParseCase{"file:b", "http://h/a", "file:///b"}));

TEST(Url, Parts) {
  const std::optional<Url> url = Url::Parse("https://u:p@example.com:8080/a/b?q#f");
  ASSERT_TRUE(url);
  EXPECT_EQ(url->origin(), "https://example.com:8080");
  EXPECT_EQ(url->protocol(), "https:");
  EXPECT_EQ(url->username(), "u");
  EXPECT_EQ(url->password(), "p");
  EXPECT_EQ(url->host(), "example.com:8080");
  EXPECT_EQ(url->hostname(), "example.com");
  EXPECT_EQ(url->port(), "8080");
  EXPECT_EQ(url->pathname(), "/a/b");
  EXPECT_EQ(url->search(), "?q");
  EXPECT_EQ(url->hash(), "#f");
}

TEST(Url, EmptyParts) {
  const std::optional<Url> url = Url::Parse("data:,a?#");
  ASSERT_TRUE(url);
  EXPECT_EQ(url->origin(), "null");
  EXPECT_EQ(url->host(), "");
  EXPECT_EQ(url->hostname(), "");
  EXPECT_EQ(url->port(), "");
  EXPECT_EQ(url->pathname(), ",a");
  EXPECT_EQ(url->search(), "");
  EXPECT_EQ(url->hash(), "");
}

TEST(Url, Origin) {
  const auto origin = [](std::string_view input) { return Url::Parse(input).value().origin(); };
  EXPECT_EQ(origin("ftp://h:21/"), "ftp://h");
  EXPECT_EQ(origin("file:///a"), "null");
  EXPECT_EQ(origin("blob:https://h:1/a"), "https://h:1");
  EXPECT_EQ(origin("blob:ftp://h/a"), "null");
  EXPECT_EQ(origin("blob:blob:https://h/a"), "null");
  EXPECT_EQ(origin("blob:"), "null");
}

struct SetterCase {
  std::string_view href;
  bool (Url::*setter)(std::string_view);
  std::string_view value;
  std::string_view expected;
};

class UrlSetterTest : public testing::TestWithParam<SetterCase> {};

TEST_P(UrlSetterTest, GivesHref) {
  const SetterCase& param = GetParam();
  std::optional<Url> url = Url::Parse(param.href);
  ASSERT_TRUE(url) << param.href;
  ((*url).*param.setter)(param.value);
  EXPECT_EQ(url->href(), param.expected) << param.href << " with " << param.value;
  EXPECT_THAT(Resolve(url->href()), Optional(Eq(url->href())));
}

INSTANTIATE_TEST_SUITE_P(
    Protocol, UrlSetterTest,
    testing::Values(SetterCase{"http://h/", &Url::setProtocol, "HTTPS", "https://h/"},
                    SetterCase{"http://h:443/", &Url::setProtocol, "https:x", "https://h/"},
                    SetterCase{"http://h/", &Url::setProtocol, "foo", "http://h/"},
                    SetterCase{"foo://h/", &Url::setProtocol, "http", "foo://h/"},
                    SetterCase{"foo://h/", &Url::setProtocol, "bar", "bar://h/"},
                    SetterCase{"http://h:1/", &Url::setProtocol, "file", "http://h:1/"},
                    SetterCase{"file:///a", &Url::setProtocol, "http", "file:///a"},
                    SetterCase{"http://h/", &Url::setProtocol, "", "http://h/"},
                    SetterCase{"http://h/", &Url::setProtocol, "1", "http://h/"}));

INSTANTIATE_TEST_SUITE_P(
    Authority, UrlSetterTest,
    testing::Values(SetterCase{"http://h/", &Url::setUsername, "a@\t", "http://a%40%09@h/"},
                    SetterCase{"file://h/", &Url::setUsername, "a", "file://h/"},
                    SetterCase{"data:a", &Url::setUsername, "a", "data:a"},
                    SetterCase{"http://u@h/", &Url::setPassword, "a:b", "http://u:a%3Ab@h/"},
                    SetterCase{"http://u:p@h/", &Url::setPassword, "", "http://u@h/"},
                    SetterCase{"http://h:81/", &Url::setHost, "I", "http://i:81/"},
                    SetterCase{"http://h:81/", &Url::setHost, "i:82/x", "http://i:82/"},
                    SetterCase{"http://h:81/", &Url::setHost, "i:80", "http://i/"},
                    SetterCase{"http://h:81/", &Url::setHost, "i:x", "http://i:81/"},
                    SetterCase{"http://h:81/", &Url::setHost, "i:65536", "http://i:81/"},
                    SetterCase{"http://h/", &Url::setHost, "", "http://h/"},
                    SetterCase{"http://h/", &Url::setHost, "a b", "http://h/"},
                    SetterCase{"foo://h/a", &Url::setHost, "", "foo:///a"},
                    SetterCase{"foo://u@h/a", &Url::setHost, "", "foo://u@h/a"},
                    SetterCase{"foo:/a", &Url::setHost, "h", "foo://h/a"},
                    SetterCase{"foo:/a", &Url::setHost, "", "foo:///a"},
                    SetterCase{"foo:/.//a", &Url::setHostname, "", "foo:////a"},
                    SetterCase{"data:a", &Url::setHost, "h", "data:a"},
                    SetterCase{"file://h/a", &Url::setHost, "localhost", "file:///a"},
                    SetterCase{"file://h/a", &Url::setHost, "i:1", "file://h/a"},
                    SetterCase{"http://h:81/", &Url::setHostname, "i\\j", "http://i:81/"},
                    SetterCase{"http://h:81/", &Url::setHostname, "i:82", "http://h:81/"},
                    SetterCase{"http://h:81/", &Url::setHostname, "[::1]", "http://[::1]:81/"},
                    SetterCase{"http://h/", &Url::setPort, "8\t1x", "http://h:81/"},
                    SetterCase{"http://h:81/", &Url::setPort, "80", "http://h/"},
                    SetterCase{"http://h:81/", &Url::setPort, "", "http://h/"},
                    SetterCase{"http://h:81/", &Url::setPort, "x", "http://h:81/"},
                    SetterCase{"http://h:81/", &Url::setPort, "65536", "http://h:81/"},
                    SetterCase{"file://h/", &Url::setPort, "81", "file://h/"}));

INSTANTIATE_TEST_SUITE_P(
    PathQueryAndFragment, UrlSetterTest,
    testing::Values(SetterCase{"http://h/a?q", &Url::setPathname, "b/../c?#", "http://h/c%3F%23?q"},
                    SetterCase{"http://h/a", &Url::setPathname, "", "http://h/"},
                    SetterCase{"foo://h/a", &Url::setPathname, "", "foo://h"},
                    SetterCase{"foo:/a", &Url::setPathname, "", "foo:/"},
                    SetterCase{"foo:/a", &Url::setPathname, "//b", "foo:/.//b"},
                    SetterCase{"data:a", &Url::setPathname, "b", "data:a"},
                    SetterCase{"file:///a", &Url::setPathname, "C|/b", "file:///C:/b"},
                    SetterCase{"http://h/?q#f", &Url::setSearch, "?a'#", "http://h/?a%27%23#f"},
                    SetterCase{"http://h/?q#f", &Url::setSearch, "", "http://h/#f"},
                    SetterCase{"http://h/", &Url::setSearch, "?", "http://h/?"},
                    SetterCase{"http://h/?q#f", &Url::setHash, "##a b", "http://h/?q##a%20b"},
                    SetterCase{"http://h/?q#f", &Url::setHash, "", "http://h/?q"},
                    SetterCase{"data:a", &Url::setHash, "f", "data:a#f"}));

TEST(Url, SettersTellWhetherTheUrlCanHaveThePart) {
  Url opaque = Url::Parse("data:a").value();
  Url file = Url::Parse("file:///a").value();
  for (const auto setter : {&Url::setUsername, &Url::setPassword, &Url::setPort}) {
    EXPECT_FALSE((opaque.*setter)("1"));
    EXPECT_FALSE((file.*setter)("1"));
  }
  for (const auto setter : {&Url::setHost, &Url::setHostname, &Url::setPathname}) {
    EXPECT_FALSE((opaque.*setter)("1"));
    EXPECT_TRUE((file.*setter)("a b"));
  }
  for (const auto setter : {&Url::setProtocol, &Url::setSearch, &Url::setHash}) {
    EXPECT_TRUE((opaque.*setter)(""));
  }
}

TEST(Url, SettersAcceptPartsOfTheSameUrl) {
  constexpr std::string_view kHref = "http://user:password@example.com:81/path/of/the/file?q#f";
  std::optional<Url> url = Url::Parse(kHref);
  ASSERT_THAT(url, testing::Ne(std::nullopt));

  EXPECT_THAT(url->setUsername(url->username()), testing::IsTrue());
  EXPECT_THAT(url->href(), testing::Eq(kHref));
  EXPECT_THAT(url->setPassword(url->password()), testing::IsTrue());
  EXPECT_THAT(url->href(), testing::Eq(kHref));
  EXPECT_THAT(url->setHostname(url->hostname()), testing::IsTrue());
  EXPECT_THAT(url->href(), testing::Eq(kHref));
  EXPECT_THAT(url->setPathname(url->pathname()), testing::IsTrue());
  EXPECT_THAT(url->href(), testing::Eq(kHref));
}

TEST(Url, RefusesTextThatIsTooLong) {
  const std::string large(Url::kMaximumSize, 'a');
  EXPECT_FALSE(Url::Parse("http://h/" + large));
  EXPECT_FALSE(Url::Parse("http://h/" + std::string(Url::kMaximumSize / 2, ' ') + 'a'));

  std::optional<Url> url = Url::Parse("http://u:p@h/a?q#f");
  ASSERT_TRUE(url);
  for (const auto setter : {&Url::setUsername, &Url::setPassword, &Url::setHost, &Url::setHostname,
                            &Url::setPathname, &Url::setSearch, &Url::setHash}) {
    ((*url).*setter)(large);
    EXPECT_EQ(url->href(), "http://u:p@h/a?q#f");
  }
}

/// Without its tabs, the value would be short enough.
TEST(Url, SettersRefuseValuesThatAreTooLong) {
  const std::string tabs(Url::kMaximumSize, '\t');
  std::optional<Url> url = Url::Parse("http://u:p@h:1/a?q#f");
  ASSERT_TRUE(url);
  EXPECT_TRUE(url->setProtocol(tabs + "ftp"));
  EXPECT_TRUE(url->setPort(tabs + '2'));
  for (const auto setter :
       {&Url::setHost, &Url::setHostname, &Url::setPathname, &Url::setSearch, &Url::setHash}) {
    EXPECT_TRUE(((*url).*setter)(tabs + 'z'));
  }
  EXPECT_EQ(url->href(), "http://u:p@h:1/a?q#f");

  EXPECT_TRUE(url->setHash(tabs.substr(1) + 'z'));
  EXPECT_EQ(url->hash(), "#z");
}

}  // namespace

}  // namespace donner::parser
