/// @file
/// The font collection answers a target without building the font dependency graph when nothing its
/// document renders can depend on a font. A dependency source that the graph knows about and that
/// shortcut misses shows up as a stale frame after a font loads, so this compares the two answers
/// over every document of the repository's SVG corpora.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/StringUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/FontResourceGraph.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/tests/MockRendererInterface.h"
#include "donner/svg/renderer/tests/SvgCorpus.h"
#include "donner/svg/resources/FontCatalogTypes.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/resources/SandboxedFileResourceLoader.h"

namespace donner::svg::components {
namespace {

using ::testing::Ge;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;
using tests::CorpusDocument;
using tests::CorpusDocuments;
using Collection = FontResourceGraph::Collection;
using Purpose = FontResourceGraph::Purpose;

/// Offers every font family that a document names and never has its bytes, so each one that a
/// document uses is a dependency that is still loading. It leaves out `serif`, the initial value of
/// `font-family`, as the bundled font catalog does. The root element always resolves the metrics of
/// its font, so offering `serif` makes nearly every document depend on a font and leaves the
/// shortcut nothing to answer.
class PendingFontProvider final : public FontFamilyProvider {
public:
  std::vector<FontFamilyInfo> families() const override { return {}; }
  bool hasFamily(std::string_view family) const override {
    return StringUtils::ToLowerAscii(family) != "serif";
  }
  FontFaceAvailability availability(std::string_view family,
                                    const FontFaceRequest&) const override {
    return {.state = FontAssetState::Absent,
            .contentId = "pending:" + StringUtils::ToLowerAscii(family)};
  }
  std::vector<uint8_t> loadFamilyData(std::string_view, const FontFaceRequest&) const override {
    return {};
  }
};

/// Whether \p answer says that nothing the target renders waits for a font.
bool IsFontIndependent(const Collection& answer) {
  return answer.dependencies.empty() && !answer.needsRender && !answer.resourceLimit;
}

bool SameAnswer(const Collection& a, const Collection& b) {
  return a.dependencies == b.dependencies && a.needsRender == b.needsRender &&
         a.resourceLimit == b.resourceLimit;
}

std::string DescribeAnswer(const Collection& answer) {
  std::ostringstream os;
  os << "{needsRender=" << answer.needsRender << ", resourceLimit=" << answer.resourceLimit
     << ", dependencies=" << ::testing::PrintToString(answer.dependencies) << "}";
  return os.str();
}

std::string DescribeTarget(const Registry& registry, Entity target) {
  std::ostringstream os;
  os << registry.get<ElementTypeComponent>(target).type() << " " << target;
  if (const auto* id = registry.try_get<IdComponent>(target)) {
    os << " id=\"" << id->id() << "\"";
  }
  return os.str();
}

/// Parse \p document so that it can load the files next to it, such as an external SVG.
std::optional<SVGDocument> ParseWithSiblingFiles(const CorpusDocument& document) {
  // The loader compares resolved paths, and runfiles can be symlinks.
  std::error_code error;
  std::filesystem::path path = std::filesystem::canonical(document.path, error);
  if (error) {
    path = document.path;
  }
  SVGDocument::Settings settings;
  settings.resourceLoader = std::make_unique<SandboxedFileResourceLoader>(path.parent_path(), path);
  return tests::ParseCorpusDocument(document, std::move(settings));
}

/// Build the render tree of \p document and lay out its text without drawing it, which leaves the
/// content that only drawing prepares, such as nested documents, reported as unprepared.
void PrepareWithoutDrawing(SVGDocument& document) {
  EXPECT_THAT(document.preflightFontResourcesForElement(document.svgElement()).status,
              Ne(FontResourcePreflight::Status::InvalidTarget));
}

/// Number of answers the shortcut gave, by purpose.
struct ShortcutAnswers {
  std::size_t completeTarget = 0;
  std::size_t renderedFrame = 0;
};

/// Compare every answer that the shortcut gives for an element of \p document with the full
/// graph's answer.
ShortcutAnswers ExpectShortcutMatchesFullGraph(const SVGDocument& document,
                                               std::string_view stage) {
  const Registry& registry = document.registry();
  const FontResourceGraph graph(registry);
  FontResourceGraphCache::Stats stats;
  FontResourceGraphCache cache(&stats);
  ShortcutAnswers answers;
  std::vector<std::string> mismatches;
  for (const Entity target : registry.view<const ElementTypeComponent>()) {
    for (const Purpose purpose : {Purpose::CompleteTarget, Purpose::RenderedFrame}) {
      // Each collection starts with its whole work ceiling, so none is refused for its size.
      stats = {};
      const Collection shortcut = cache.collect(document.handle(), target, purpose);
      if (stats.fontIndependentCollections == 0) {
        continue;
      }
      const bool rendered = purpose == Purpose::RenderedFrame;
      ++(rendered ? answers.renderedFrame : answers.completeTarget);
      const Collection full = graph.collect(registry, target, purpose);
      if (!SameAnswer(shortcut, full)) {
        mismatches.push_back(DescribeTarget(registry, target) +
                             (rendered ? ", rendered frame" : ", complete target") + ": shortcut " +
                             DescribeAnswer(shortcut) + ", full graph " + DescribeAnswer(full));
      }
    }
  }
  EXPECT_THAT(mismatches, IsEmpty()) << stage;
  return answers;
}

/// What the documents of this shard contributed.
struct CorpusTally {
  std::size_t documents = 0;        //!< Documents run.
  std::size_t unparsed = 0;         //!< Documents that do not parse.
  std::size_t answered = 0;         //!< Documents with a target that the shortcut answered.
  ShortcutAnswers shortcutAnswers;  //!< Answers compared with the full graph.

  friend std::ostream& operator<<(std::ostream& os, const CorpusTally& tally) {
    return os << tally.documents << " documents, " << tally.unparsed << " unparsed, "
              << tally.answered << " answered by the shortcut, "
              << tally.shortcutAnswers.completeTarget << " complete-target and "
              << tally.shortcutAnswers.renderedFrame << " rendered-frame answers";
  }
};

/// Documents of the test find every font family still loading.
template <typename Param>
class PendingFontsTest : public ::testing::TestWithParam<Param> {
protected:
  PendingFontsTest() : previousProvider_(FontManager::DefaultFontProvider()) {
    FontManager::SetDefaultFontProvider(&provider_);
  }
  ~PendingFontsTest() override { FontManager::SetDefaultFontProvider(previousProvider_); }

private:
  PendingFontProvider provider_;
  const FontFamilyProvider* previousProvider_;
};

class FontIndependenceCorpusTest : public PendingFontsTest<CorpusDocument> {
protected:
  static void SetUpTestSuite() { tally_ = {}; }

  /// The shards take the sorted documents in turn, so each one holds a sample of the whole corpus
  /// and has to compare its share. The bounds are fractions of the documents that the shard ran.
  static void TearDownTestSuite() {
    RecordProperty("corpus_documents", std::to_string(tally_.documents));
    RecordProperty("corpus_unparsed", std::to_string(tally_.unparsed));
    RecordProperty("corpus_answered", std::to_string(tally_.answered));
    RecordProperty("complete_target_answers",
                   std::to_string(tally_.shortcutAnswers.completeTarget));
    RecordProperty("rendered_frame_answers", std::to_string(tally_.shortcutAnswers.renderedFrame));
    if (GTEST_FLAG_GET(filter) != "*") {
      return;  // A hand-picked document need not be one that the shortcut answers.
    }
    EXPECT_LE(tally_.unparsed, tally_.documents / 100) << tally_;
    EXPECT_GE(tally_.answered, tally_.documents / 2) << tally_;
    EXPECT_GE(tally_.shortcutAnswers.completeTarget, tally_.documents * 6) << tally_;
    EXPECT_GE(tally_.shortcutAnswers.renderedFrame, tally_.documents * 3) << tally_;
  }

  static inline CorpusTally tally_;
};

TEST_P(FontIndependenceCorpusTest, ShortcutMatchesTheFullGraph) {
  ++tally_.documents;
  std::optional<SVGDocument> document = ParseWithSiblingFiles(GetParam());
  if (!document) {
    ++tally_.unparsed;
    GTEST_SKIP() << "Does not parse: " << GetParam();
  }

  PrepareWithoutDrawing(*document);
  const ShortcutAnswers prepared = ExpectShortcutMatchesFullGraph(*document, "before drawing");

  ::testing::NiceMock<tests::MockRendererInterface> backend;
  RendererDriver driver(backend);
  driver.draw(*document);
  const ShortcutAnswers drawn = ExpectShortcutMatchesFullGraph(*document, "after drawing");

  tally_.shortcutAnswers.completeTarget += prepared.completeTarget + drawn.completeTarget;
  tally_.shortcutAnswers.renderedFrame += prepared.renderedFrame + drawn.renderedFrame;
  if (prepared.completeTarget + drawn.completeTarget > 0) {
    ++tally_.answered;
  }
}

INSTANTIATE_TEST_SUITE_P(Corpus, FontIndependenceCorpusTest, ::testing::ValuesIn(CorpusDocuments()),
                         [](const ::testing::TestParamInfo<CorpusDocument>& info) {
                           return info.param.name;
                         });

TEST(FontIndependenceCorpusContentsTest, BothCorporaArePresent) {
  std::size_t resvg = 0;
  std::size_t testdata = 0;
  for (const CorpusDocument& document : CorpusDocuments()) {
    resvg += document.name.starts_with("resvg_") ? 1 : 0;
    testdata += document.name.starts_with("testdata_") ? 1 : 0;
  }
  EXPECT_THAT(resvg, Ge(1500u));
  EXPECT_THAT(testdata, Ge(75u));
}

/// A corpus document that the shortcut has to leave to the full graph because of one source.
struct FontSourceWitness {
  std::string_view source;    //!< Alphanumeric test name of the source.
  std::string_view document;  //!< Name of the corpus document.

  friend std::ostream& operator<<(std::ostream& os, const FontSourceWitness& witness) {
    return os << witness.source << " in " << witness.document;
  }
};

class FontSourceWitnessTest : public PendingFontsTest<FontSourceWitness> {};

/// The corpus comparison notices a source that the shortcut misses only if some document has that
/// source and the full graph reports it. Each of these documents does. Most documents with text
/// also record font metrics, which keep them with the full graph on their own. The text document
/// here takes its metrics from a font that it embeds, so only its text depends on a pending family.
TEST_P(FontSourceWitnessTest, OnlyTheFullGraphAnswers) {
  const std::vector<CorpusDocument> documents = CorpusDocuments();
  const auto found = std::find_if(
      documents.begin(), documents.end(),
      [](const CorpusDocument& document) { return document.name == GetParam().document; });
  ASSERT_THAT(found, Ne(documents.end())) << GetParam();
  std::optional<SVGDocument> document = ParseWithSiblingFiles(*found);
  ASSERT_THAT(document, ::testing::Optional(::testing::_)) << GetParam();

  PrepareWithoutDrawing(*document);
  EXPECT_EQ(ExpectShortcutMatchesFullGraph(*document, "before drawing").completeTarget, 0u)
      << "the shortcut must leave this document to the full graph";

  const Registry& registry = document->registry();
  const FontResourceGraph graph(registry);
  std::vector<std::string> dependentTargets;
  for (const Entity target : registry.view<const ElementTypeComponent>()) {
    const Collection full = graph.collect(registry, target);
    if (!IsFontIndependent(full)) {
      dependentTargets.push_back(DescribeTarget(registry, target) + " " + DescribeAnswer(full));
    }
  }
  EXPECT_THAT(dependentTargets, Not(IsEmpty()))
      << "the full graph no longer reports this source, so the corpus cannot notice its loss";
}

INSTANTIATE_TEST_SUITE_P(
    Sources, FontSourceWitnessTest,
    ::testing::Values(FontSourceWitness{"Text", "testdata_regressions_optical_pill_button"},
                      FontSourceWitness{"FontRelativeLength", "resvg_shapes_rect_ch_values"},
                      FontSourceWitness{"SvgImage", "resvg_structure_image_embedded_svg"},
                      FontSourceWitness{"ExternalUse", "testdata_use_external_svg"},
                      FontSourceWitness{"FilterImage", "resvg_filters_feImage_link_to_an_element"},
                      FontSourceWitness{"FilterFunctionList",
                                        "resvg_filters_filter_functions_two_urls"}),
    [](const ::testing::TestParamInfo<FontSourceWitness>& info) {
      return std::string(info.param.source);
    });

}  // namespace
}  // namespace donner::svg::components
