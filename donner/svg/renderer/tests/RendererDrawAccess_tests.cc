/**
 * @file Tests of the document access that `draw()` takes. The caller needs none, a caller that
 * already holds access keeps it, and a concurrent-DOM frame is replayed without any.
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/tests/Runfiles.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVG.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/resources/SubDocumentCache.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererTinySkia.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"
#include "donner/svg/tests/ParserTestUtils.h"

namespace donner::svg {
namespace {

constexpr std::string_view kRedRect = R"(<rect width="9" height="9" fill="red"/>)";
constexpr std::string_view kBlueRect = R"(<rect width="9" height="9" fill="blue"/>)";
constexpr std::string_view kWideRect = R"(<rect width="14" height="9" fill="red"/>)";

/// What a single-threaded document with \p fragment draws.
RendererBitmap Reference(std::string_view fragment) {
  SVGDocument document = instantiateSubtree(fragment);
  Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
}

class RendererDrawAccessTest : public testing::TestWithParam<ThreadingMode> {
protected:
  /// A document with \p fragment in the threading mode under test.
  static SVGDocument MakeDocument(std::string_view fragment) {
    SVGDocument document = instantiateSubtree(fragment);
    document.setThreadingMode(GetParam());
    return document;
  }

  /// Whether the document tracks access at all in the threading mode under test.
  static bool TracksAccess() { return GetParam() == ThreadingMode::ConcurrentDom; }
};

TEST_P(RendererDrawAccessTest, CallerNeedsNoAccess) {
  SVGDocument document = MakeDocument(kRedRect);
  Renderer renderer;
  renderer.draw(document);
  EXPECT_FALSE(document.handle()->currentThreadHasAccess());
  editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), Reference(kRedRect),
                                       "draw_without_access",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST_P(RendererDrawAccessTest, CallerWithAWarningSinkNeedsNoAccess) {
  SVGDocument document = MakeDocument(kRedRect);
  Renderer renderer;
  ParseWarningSink warnings;
  renderer.draw(document, warnings);
  EXPECT_FALSE(document.handle()->currentThreadHasAccess());
  editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), Reference(kRedRect),
                                       "draw_with_warning_sink_without_access",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST_P(RendererDrawAccessTest, LaterDrawShowsAChangedOutline) {
  SVGDocument document = MakeDocument(kRedRect);
  std::optional<SVGElement> rect = document.querySelector("rect");
  ASSERT_THAT(rect, testing::Ne(std::nullopt));
  Renderer renderer;
  renderer.draw(document);
  rect->setAttribute("width", "14");
  renderer.draw(document);
  editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), Reference(kWideRect),
                                       "draw_after_outline_change",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST_P(RendererDrawAccessTest, CallerKeepsItsWriteAccess) {
  SVGDocument document = MakeDocument(kRedRect);
  Renderer renderer;
  {
    const DocumentWriteAccess access = document.writeAccess();
    renderer.draw(document);
    EXPECT_EQ(document.handle()->currentThreadHasWriteAccess(), TracksAccess());
  }
  EXPECT_FALSE(document.handle()->currentThreadHasAccess());
  editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), Reference(kRedRect),
                                       "draw_under_write_access",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST_P(RendererDrawAccessTest, OnlyReaderKeepsItsReadAccess) {
  SVGDocument document = MakeDocument(kRedRect);
  Renderer renderer;
  {
    const DocumentReadAccess access = document.readAccess();
    renderer.draw(document);
    EXPECT_FALSE(document.handle()->currentThreadHasWriteAccess());
    EXPECT_EQ(document.handle()->currentThreadHasAccess(), TracksAccess());
  }
  EXPECT_FALSE(document.handle()->currentThreadHasAccess());
  editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), Reference(kRedRect),
                                       "draw_under_read_access",
                                       editor::tests::PixelmatchIdentityParams());
}

INSTANTIATE_TEST_SUITE_P(ThreadingModes, RendererDrawAccessTest,
                         testing::Values(ThreadingMode::SingleThreaded,
                                         ThreadingMode::ConcurrentDom),
                         [](const testing::TestParamInfo<ThreadingMode>& info) {
                           return info.param == ThreadingMode::ConcurrentDom ? "ConcurrentDom"
                                                                             : "SingleThreaded";
                         });

/// Records whether the drawing thread holds document access when a frame starts. If it does not,
/// changes the document from another thread there and waits for that change.
class MutateAtFrameStart : public RendererTinySkia {
public:
  MutateAtFrameStart(SVGDocument& document, SVGElement element)
      : document_(document), element_(std::move(element)) {}

  void beginFrame(const RenderViewport& viewport) override {
    ++frames;
    heldAccess = document_.handle()->currentThreadHasAccess();
    if (!heldAccess) {
      std::thread([this] { element_.setAttribute("fill", "blue"); }).join();
    }
    RendererTinySkia::beginFrame(viewport);
  }

  int frames = 0;           ///< Frames begun.
  bool heldAccess = false;  ///< Whether the drawing thread held document access at frame start.

private:
  SVGDocument& document_;
  SVGElement element_;
};

TEST(RendererDrawAccessConcurrentTest, FrameIsReplayedWithoutDocumentAccess) {
  SVGDocument expectedDocument = instantiateSubtree(kRedRect);
  RendererTinySkia reference;
  reference.draw(expectedDocument);

  for (const bool retained : {false, true}) {
    SCOPED_TRACE(testing::Message() << "retained spans " << retained);
    SVGDocument document = instantiateSubtree(kRedRect);
    std::optional<SVGElement> rect = document.querySelector("rect");
    ASSERT_THAT(rect, testing::Ne(std::nullopt));
    document.setThreadingMode(ThreadingMode::ConcurrentDom);
    MutateAtFrameStart renderer(document, *rect);
    renderer.setRetainedSpansEnabled(retained);
    renderer.draw(document);

    EXPECT_EQ(renderer.frames, 1);
    EXPECT_FALSE(renderer.heldAccess);
    EXPECT_THAT(rect->getAttribute("fill"), testing::Optional(RcString("blue")));
    editor::tests::CompareBitmapToBitmap(
        renderer.takeSnapshot(), reference.takeSnapshot(),
        std::string("draw_replayed_without_access_") + (retained ? "retained" : "plain"),
        editor::tests::PixelmatchIdentityParams());
  }
}

/// Read access that cannot be upgraded aborts the draw with a message that names the cause.
TEST(RendererDrawAccessDeathTest, ReadAccessNextToAnotherReaderAborts) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  SVGDocument document = instantiateSubtree(kRedRect);
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  EXPECT_DEATH(
      {
        std::latch otherReads(1);
        std::latch drawn(1);
        std::thread other([&] {
          const DocumentReadAccess access = document.readAccess();
          otherReads.count_down();
          drawn.wait();
        });
        otherReads.wait();
        const DocumentReadAccess access = document.readAccess();
        Renderer renderer;
        renderer.draw(document);
        drawn.count_down();
        other.join();
      },
      "Cannot implicitly upgrade document read access");
}

/// Two threads draw one document while a third changes its fill. The changes start once both have
/// drawn a frame, and both go on drawing during the changes. Every frame shows the document before
/// or after a change, and a later draw shows the last change.
TEST(RendererDrawAccessConcurrentTest, SeveralThreadsDrawAndChangeOneDocument) {
  constexpr int kChanges = 20;
  // The document lock is not fair, so the drawing threads must not wait for the changes forever.
  constexpr int kMaxFrames = 200;
  const RendererBitmap red = Reference(kRedRect);
  const RendererBitmap blue = Reference(kBlueRect);

  SVGDocument document = instantiateSubtree(kRedRect);
  std::optional<SVGElement> rect = document.querySelector("rect");
  ASSERT_THAT(rect, testing::Ne(std::nullopt));
  document.setThreadingMode(ThreadingMode::ConcurrentDom);

  std::latch bothDrewAFrame(2);
  std::atomic<bool> changesDone = false;
  std::vector<RendererBitmap> frames[2];
  const auto drawFrames = [&](std::vector<RendererBitmap>& out) {
    Renderer renderer;
    renderer.draw(document);
    out.push_back(renderer.takeSnapshot());
    bothDrewAFrame.count_down();
    for (int i = 0; i < kMaxFrames && !changesDone.load(std::memory_order_acquire); ++i) {
      renderer.draw(document);
      out.push_back(renderer.takeSnapshot());
    }
  };
  std::thread first(drawFrames, std::ref(frames[0]));
  std::thread second(drawFrames, std::ref(frames[1]));
  std::thread writer([&] {
    bothDrewAFrame.wait();
    for (int i = 0; i < kChanges; ++i) {
      rect->setAttribute("fill", i % 2 == 0 ? "red" : "blue");
    }
    changesDone.store(true, std::memory_order_release);
  });
  first.join();
  second.join();
  writer.join();

  for (const std::vector<RendererBitmap>& threadFrames : frames) {
    for (const RendererBitmap& frame : threadFrames) {
      ASSERT_FALSE(frame.pixels.empty());
      const bool isBlue = frame.pixels[2] > frame.pixels[0];
      editor::tests::CompareBitmapToBitmap(frame, isBlue ? blue : red, "frame_during_changes",
                                           editor::tests::PixelmatchIdentityParams());
    }
  }

  Renderer renderer;
  renderer.draw(document);
  editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), blue, "frame_after_changes",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(RendererDrawAccessConcurrentTest, AtlasRenderInOppositeOrdersDoesNotDeadlock) {
  auto makeDoc = [](std::string_view fragment) {
    SVGDocument document = instantiateSubtree(fragment, {}, Vector2i(16, 16));
    document.setThreadingMode(ThreadingMode::ConcurrentDom);
    return document;
  };

  struct SharedState {
    std::array<SVGDocument, 4> docs;
    SVGDocument* docLow = nullptr;
    SVGDocument* docMid1 = nullptr;
    SVGDocument* docMid2 = nullptr;
    SVGDocument* docHigh = nullptr;
    std::array<AtlasDocumentPlacement, 3> order1{};
    std::array<AtlasDocumentPlacement, 3> order2{};
    std::promise<RendererBitmap> p1;
    std::promise<RendererBitmap> p2;
    std::latch started{2};
  };

  auto state = std::make_shared<SharedState>();
  state->docs = {makeDoc(R"(<rect width="16" height="16" fill="red"/>)"),
                 makeDoc(R"(<rect width="16" height="16" fill="blue"/>)"),
                 makeDoc(R"(<rect width="16" height="16" fill="green"/>)"),
                 makeDoc(R"(<rect width="16" height="16" fill="yellow"/>)")};
  std::array<SVGDocument*, 4> sortedDocs = {&state->docs[0], &state->docs[1], &state->docs[2],
                                            &state->docs[3]};
  std::sort(sortedDocs.begin(), sortedDocs.end(),
            [](const SVGDocument* lhs, const SVGDocument* rhs) {
              return std::less<const DocumentState*>{}(lhs->handle().get(), rhs->handle().get());
            });
  state->docLow = sortedDocs[0];
  state->docMid1 = sortedDocs[1];
  state->docMid2 = sortedDocs[2];
  state->docHigh = sortedDocs[3];

  state->order1 = {{{state->docLow, Vector2i(0, 0)},
                    {state->docMid1, Vector2i(16, 0)},
                    {state->docHigh, Vector2i(32, 0)}}};
  state->order2 = {{{state->docHigh, Vector2i(0, 0)},
                    {state->docMid2, Vector2i(16, 0)},
                    {state->docLow, Vector2i(32, 0)}}};

  Renderer refRenderer1;
  const RendererBitmap expected1 =
      RenderDocumentsToAtlasBitmap(refRenderer1, state->order1, Vector2i(48, 16));
  Renderer refRenderer2;
  const RendererBitmap expected2 =
      RenderDocumentsToAtlasBitmap(refRenderer2, state->order2, Vector2i(48, 16));

  const std::uint64_t lowBefore = state->docLow->handle()->accessDiagnostics().writeLocksAcquired;

  std::future<RendererBitmap> f1 = state->p1.get_future();
  std::future<RendererBitmap> f2 = state->p2.get_future();
  std::thread t1;
  std::thread t2;

  {
    const DocumentReadAccess holdMid1 = state->docMid1->readAccess();
    const DocumentReadAccess holdMid2 = state->docMid2->readAccess();

    t1 = std::thread([state] {
      Renderer renderer;
      state->started.count_down();
      state->p1.set_value(RenderDocumentsToAtlasBitmap(renderer, state->order1, Vector2i(48, 16)));
    });
    t2 = std::thread([state] {
      Renderer renderer;
      state->started.count_down();
      state->p2.set_value(RenderDocumentsToAtlasBitmap(renderer, state->order2, Vector2i(48, 16)));
    });
    state->started.wait();

    // Wait for a thread to lock docLow and block on a reader guard before releasing.
    bool lowLocked = false;
    const auto waitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < waitDeadline) {
      lowLocked = state->docLow->handle()->accessDiagnostics().writeLocksAcquired > lowBefore;
      if (lowLocked) {
        break;
      }
      std::this_thread::yield();
    }
    EXPECT_TRUE(lowLocked) << "thread 1 did not acquire docLow before releasing reader guards";
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  const bool done1 = f1.wait_until(deadline) == std::future_status::ready;
  const bool done2 = f2.wait_until(deadline) == std::future_status::ready;
  EXPECT_TRUE(done1) << "atlas thread 1 deadlocked";
  EXPECT_TRUE(done2) << "atlas thread 2 deadlocked";
  if (!done1 || !done2) {
    // Shared state is owned by shared_ptr, so detaching on a deadlock regression cannot UAF.
    if (done1) {
      t1.join();
    } else {
      t1.detach();
    }
    if (done2) {
      t2.join();
    } else {
      t2.detach();
    }
    return;
  }

  t1.join();
  t2.join();
  editor::tests::CompareBitmapToBitmap(f1.get(), expected1, "atlas_order1",
                                       editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(f2.get(), expected2, "atlas_order2",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(RendererDrawAccessConcurrentTest, AtlasRenderDuplicateAndOppositeOrderSequentialForTsan) {
  auto makeDoc = [](std::string_view fragment) {
    SVGDocument document = instantiateSubtree(fragment, {}, Vector2i(16, 16));
    document.setThreadingMode(ThreadingMode::ConcurrentDom);
    return document;
  };
  SVGDocument docA = makeDoc(R"(<rect width="16" height="16" fill="red"/>)");
  SVGDocument docB = makeDoc(R"(<rect width="16" height="16" fill="blue"/>)");
  SVGDocument docACopy = docA;

  const AtlasDocumentPlacement orderAB[] = {{&docA, Vector2i(0, 0)}, {&docB, Vector2i(16, 0)}};
  const AtlasDocumentPlacement orderBA[] = {{&docB, Vector2i(0, 0)}, {&docA, Vector2i(16, 0)}};
  const AtlasDocumentPlacement orderAA[] = {{&docA, Vector2i(0, 0)}, {&docA, Vector2i(16, 0)}};
  const AtlasDocumentPlacement orderAliased[] = {{&docA, Vector2i(0, 0)},
                                                 {&docACopy, Vector2i(16, 0)}};

  Renderer r1;
  std::thread t1(
      [&] { EXPECT_FALSE(RenderDocumentsToAtlasBitmap(r1, orderAB, Vector2i(32, 16)).empty()); });
  t1.join();

  Renderer r2;
  std::thread t2(
      [&] { EXPECT_FALSE(RenderDocumentsToAtlasBitmap(r2, orderBA, Vector2i(32, 16)).empty()); });
  t2.join();

  Renderer r3;
  EXPECT_FALSE(RenderDocumentsToAtlasBitmap(r3, orderAA, Vector2i(32, 16)).empty());

  const std::uint64_t locksBefore = docA.handle()->accessDiagnostics().writeLocksAcquired;
  Renderer r4;
  EXPECT_FALSE(RenderDocumentsToAtlasBitmap(r4, orderAliased, Vector2i(32, 16)).empty());
  EXPECT_EQ(docA.handle()->accessDiagnostics().writeLocksAcquired - locksBefore, 1u);
}

namespace {

constexpr std::string_view kTinyPngBase64 =
    "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAEUlEQVR42mP4z8DwH4QZYAwAR8oH+"
    "Rq28akAAAAASUVORK5CYII=";

std::vector<uint8_t> LoadAhemBytes() {
  std::ifstream file(
      Runfiles::instance().Rlocation("third_party/web-platform-tests/fonts/Ahem.ttf"),
      std::ios::binary);
  EXPECT_TRUE(file.good());
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::vector<uint8_t> LoadTinyPngBytes() {
  auto decoded = DecodeBase64Data(kTinyPngBase64);
  EXPECT_THAT(decoded, NoParseError());
  return decoded.hasResult() ? std::move(decoded.result()) : std::vector<uint8_t>{};
}

void TrustStylesheetFontSources(SVGDocument& document) {
  document.registry().view<components::StylesheetComponent>().each([](auto& sheet) {
    sheet.stylesheet.editFontFaces([](css::FontFace& face) {
      for (css::FontFaceSource& source : face.sources) {
        source.trusted = true;
      }
    });
  });
}

class MapResourceLoader : public ResourceLoaderInterface {
public:
  MapResourceLoader(std::vector<std::pair<std::string, std::vector<uint8_t>>> files,
                    std::function<void(std::string_view)> onFetch)
      : files_(std::move(files)), onFetch_(std::move(onFetch)) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    onFetch_(url);
    for (const auto& [name, bytes] : files_) {
      if (name == url) {
        return bytes;
      }
    }
    return ResourceLoaderError::NotFound;
  }

private:
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files_;
  std::function<void(std::string_view)> onFetch_;
};

SVGDocument ParseWithExternalResources(std::string_view source,
                                       std::unique_ptr<ResourceLoaderInterface> loader,
                                       ThreadingMode mode) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SVGDocument::Settings settings;
  settings.resourceLoader = std::move(loader);
  auto parsed = parser::SVGParser::ParseSVG(source, warnings, parser::SVGParser::Options(),
                                            std::move(settings));
  EXPECT_THAT(parsed, NoParseError());
  SVGDocument doc = std::move(parsed.result());
  TrustStylesheetFontSources(doc);
  doc.setThreadingMode(mode);
  return doc;
}

}  // namespace

TEST(RendererDrawAccessConcurrentTest, DrawPathsLoadExternalFontAndImageOutsideWriteAccess) {
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="80" height="40">
      <style>@font-face { font-family: ExternalAhem; src: url(external.ttf); }</style>
      <image x="0" y="0" width="20" height="20" href="external.png"/>
      <text x="24" y="20" font-family="ExternalAhem" font-size="16">AA</text>
    </svg>
  )svg";

  const std::vector<uint8_t> ahem = LoadAhemBytes();
  const std::vector<uint8_t> png = LoadTinyPngBytes();
  const std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"external.ttf", ahem},
      {"external.png", png},
  };

  SVGDocument reference = ParseWithExternalResources(
      kSource, std::make_unique<MapResourceLoader>(files, [](std::string_view) {}),
      ThreadingMode::SingleThreaded);
  Renderer refRenderer;
  refRenderer.draw(reference);
  const RendererBitmap expected = refRenderer.takeSnapshot();

  enum class DrawEntry {
    RendererDraw,
    DriverDraw,
    DriverDrawViewport,
  };
  for (const DrawEntry entry :
       {DrawEntry::RendererDraw, DrawEntry::DriverDraw, DrawEntry::DriverDrawViewport}) {
    SCOPED_TRACE(static_cast<int>(entry));
    std::atomic<bool> sawFont = false;
    std::atomic<bool> sawImage = false;
    std::atomic<bool> sawWriteAccess = false;
    SVGDocument document;
    auto loader = std::make_unique<MapResourceLoader>(files, [&](std::string_view url) {
      if (document.handle()->currentThreadHasWriteAccess()) {
        sawWriteAccess.store(true, std::memory_order_relaxed);
      }
      if (url == "external.ttf") {
        sawFont.store(true, std::memory_order_relaxed);
      } else if (url == "external.png") {
        sawImage.store(true, std::memory_order_relaxed);
      }
    });
    document = ParseWithExternalResources(kSource, std::move(loader), ThreadingMode::ConcurrentDom);

    RendererBitmap actual;
    if (entry == DrawEntry::RendererDraw) {
      Renderer renderer;
      renderer.draw(document);
      actual = renderer.takeSnapshot();
    } else if (entry == DrawEntry::DriverDraw) {
      RendererTinySkia backend;
      RendererDriver driver(backend);
      driver.draw(document);
      actual = backend.takeSnapshot();
    } else {
      RendererTinySkia backend;
      RendererDriver driver(backend);
      driver.draw(document, RenderViewport{.size = Vector2d(80, 40)}, Transform2d());
      actual = backend.takeSnapshot();
    }

    EXPECT_TRUE(sawFont.load(std::memory_order_relaxed))
        << "Expected external.ttf fetch outside document write access";
    EXPECT_TRUE(sawImage.load(std::memory_order_relaxed))
        << "Expected external.png fetch outside document write access";
    EXPECT_FALSE(sawWriteAccess.load(std::memory_order_relaxed))
        << "ResourceLoader must never run while document write access is held";
    EXPECT_FALSE(document.handle()->currentThreadHasAccess())
        << "draw() must release document access before returning";
    editor::tests::CompareBitmapToBitmap(actual, expected, "concurrent_external_resources",
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST(RendererDrawAccessConcurrentTest, DrawLoadsImportedStylesheetAndItsFontOutsideWriteAccess) {
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="80" height="40">
      <style>@import url(imported.css);</style>
      <rect width="20" height="20"/>
      <text x="24" y="20" font-family="ImportedAhem" font-size="16">AA</text>
    </svg>
  )svg";
  const std::string css =
      "@font-face { font-family: ImportedAhem; src: url(imported.ttf); } "
      "rect { fill: rgb(0, 128, 0); }";
  const std::vector<uint8_t> cssBytes(css.begin(), css.end());
  const std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"imported.css", cssBytes},
      {"imported.ttf", LoadAhemBytes()},
  };

  SVGDocument reference = ParseWithExternalResources(
      kSource, std::make_unique<MapResourceLoader>(files, [](std::string_view) {}),
      ThreadingMode::SingleThreaded);
  Renderer refRenderer;
  refRenderer.draw(reference);
  const RendererBitmap expected = refRenderer.takeSnapshot();

  std::atomic<bool> sawCss = false;
  std::atomic<bool> sawFont = false;
  std::atomic<bool> sawWriteAccess = false;
  SVGDocument document;
  auto loader = std::make_unique<MapResourceLoader>(files, [&](std::string_view url) {
    if (document.handle()->currentThreadHasWriteAccess()) {
      sawWriteAccess.store(true, std::memory_order_relaxed);
    }
    if (url == "imported.css") {
      sawCss.store(true, std::memory_order_relaxed);
    } else if (url == "imported.ttf") {
      sawFont.store(true, std::memory_order_relaxed);
    }
  });
  document = ParseWithExternalResources(kSource, std::move(loader), ThreadingMode::ConcurrentDom);

  Renderer renderer;
  renderer.draw(document);
  EXPECT_TRUE(sawCss.load(std::memory_order_relaxed))
      << "Expected imported.css fetch outside document write access";
  EXPECT_TRUE(sawFont.load(std::memory_order_relaxed))
      << "Expected imported.ttf fetch discovered after installing imported.css";
  EXPECT_FALSE(sawWriteAccess.load(std::memory_order_relaxed))
      << "ResourceLoader must never run while document write access is held";
  editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), expected,
                                       "concurrent_external_css_import",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(RendererDrawAccessConcurrentTest, DrawInterruptiblyCancelsDuringBatchPrefetch) {
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">
      <image x="0" y="0" width="20" height="20" href="first.png"/>
      <image x="20" y="0" width="20" height="20" href="second.png"/>
    </svg>
  )svg";
  const std::vector<uint8_t> png = LoadTinyPngBytes();
  const std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"first.png", png},
      {"second.png", png},
  };

  std::atomic<bool> cancelled = false;
  std::atomic<int> fetchCount = 0;
  std::atomic<bool> sawWriteAccess = false;
  SVGDocument document;
  auto loader = std::make_unique<MapResourceLoader>(files, [&](std::string_view /*url*/) {
    if (document.handle()->currentThreadHasWriteAccess()) {
      sawWriteAccess.store(true, std::memory_order_relaxed);
    }
    fetchCount.fetch_add(1, std::memory_order_relaxed);
    cancelled.store(true, std::memory_order_relaxed);
  });
  document = ParseWithExternalResources(kSource, std::move(loader), ThreadingMode::ConcurrentDom);

  RendererTinySkia backend;
  RendererDriver driver(backend);
  const bool completed =
      driver.drawInterruptibly(document, RenderViewport{.size = Vector2d(40, 20)}, Transform2d(),
                               [&] { return cancelled.load(std::memory_order_relaxed); });
  EXPECT_FALSE(completed);
  EXPECT_EQ(fetchCount.load(std::memory_order_relaxed), 1)
      << "Batch prefetch must stop promptly when shouldCancel triggers between URLs";
  EXPECT_FALSE(sawWriteAccess.load(std::memory_order_relaxed));
  EXPECT_FALSE(document.handle()->currentThreadHasAccess());
}

TEST(RendererDrawAccessConcurrentTest, RepeatedCancelledDrawsExhaustAttemptLimit) {
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">
      <image x="0" y="0" width="20" height="20" href="first.png"/>
      <image x="20" y="0" width="20" height="20" href="second.png"/>
    </svg>
  )svg";
  const std::vector<uint8_t> png = LoadTinyPngBytes();
  const std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"first.png", png},
      {"second.png", png},
  };

  std::atomic<bool> cancelled = false;
  std::atomic<size_t> fetchCount = 0;
  SVGDocument document = ParseWithExternalResources(
      kSource,
      std::make_unique<MapResourceLoader>(files,
                                          [&](std::string_view /*url*/) {
                                            fetchCount.fetch_add(1, std::memory_order_relaxed);
                                            cancelled.store(true, std::memory_order_relaxed);
                                          }),
      ThreadingMode::ConcurrentDom);

  RendererTinySkia backend;
  RendererDriver driver(backend);
  constexpr size_t kLimit = components::ResourceManagerContext::kMaximumResourceFetchAttempts;
  for (size_t i = 0; i < kLimit + 5; ++i) {
    cancelled.store(false, std::memory_order_relaxed);
    const bool completed =
        driver.drawInterruptibly(document, RenderViewport{.size = Vector2d(40, 20)}, Transform2d(),
                                 [&] { return cancelled.load(std::memory_order_relaxed); });
    EXPECT_EQ(completed, i >= kLimit);
  }
  EXPECT_EQ(fetchCount.load(std::memory_order_relaxed), kLimit)
      << "Repeated cancelled draws must not refund executed attempts";
}

TEST(RendererDrawAccessConcurrentTest,
     AtlasAndRenderElementLoadExternalResourcesOutsideWriteAccess) {
  constexpr std::string_view kSourceA = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">
      <style>@font-face { font-family: ExternalAhem; src: url(a.ttf); }</style>
      <image x="0" y="0" width="16" height="16" href="a.png"/>
      <text x="18" y="16" font-family="ExternalAhem" font-size="14">A</text>
    </svg>
  )svg";
  constexpr std::string_view kSourceB = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">
      <image x="0" y="0" width="16" height="16" href="b.png"/>
    </svg>
  )svg";
  const std::vector<uint8_t> ahem = LoadAhemBytes();
  const std::vector<uint8_t> png = LoadTinyPngBytes();
  const std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"a.ttf", ahem},
      {"a.png", png},
      {"b.png", png},
  };

  SVGDocument refA = ParseWithExternalResources(
      kSourceA, std::make_unique<MapResourceLoader>(files, [](std::string_view) {}),
      ThreadingMode::SingleThreaded);
  SVGDocument refB = ParseWithExternalResources(
      kSourceB, std::make_unique<MapResourceLoader>(files, [](std::string_view) {}),
      ThreadingMode::SingleThreaded);
  Renderer refRenderer;
  const AtlasDocumentPlacement refPlacements[] = {{&refA, Vector2i(0, 0)},
                                                  {&refB, Vector2i(40, 0)}};
  const RendererBitmap expectedAtlas =
      RenderDocumentsToAtlasBitmap(refRenderer, refPlacements, Vector2i(80, 20));

  std::atomic<bool> sawAFont = false;
  std::atomic<bool> sawAImage = false;
  std::atomic<bool> sawBImage = false;
  std::atomic<bool> sawWriteAccess = false;
  SVGDocument docA;
  SVGDocument docB;
  docA = ParseWithExternalResources(
      kSourceA,
      std::make_unique<MapResourceLoader>(files,
                                          [&](std::string_view url) {
                                            if (docA.handle()->currentThreadHasWriteAccess() ||
                                                docB.handle()->currentThreadHasWriteAccess()) {
                                              sawWriteAccess.store(true, std::memory_order_relaxed);
                                            }
                                            if (url == "a.ttf") {
                                              sawAFont.store(true, std::memory_order_relaxed);
                                            } else if (url == "a.png") {
                                              sawAImage.store(true, std::memory_order_relaxed);
                                            }
                                          }),
      ThreadingMode::ConcurrentDom);
  docB = ParseWithExternalResources(
      kSourceB,
      std::make_unique<MapResourceLoader>(files,
                                          [&](std::string_view url) {
                                            if (docA.handle()->currentThreadHasWriteAccess() ||
                                                docB.handle()->currentThreadHasWriteAccess()) {
                                              sawWriteAccess.store(true, std::memory_order_relaxed);
                                            }
                                            if (url == "b.png") {
                                              sawBImage.store(true, std::memory_order_relaxed);
                                            }
                                          }),
      ThreadingMode::ConcurrentDom);

  Renderer atlasRenderer;
  const AtlasDocumentPlacement placements[] = {{&docA, Vector2i(0, 0)}, {&docB, Vector2i(40, 0)}};
  const RendererBitmap actualAtlas =
      RenderDocumentsToAtlasBitmap(atlasRenderer, placements, Vector2i(80, 20));
  EXPECT_TRUE(sawAFont.load(std::memory_order_relaxed));
  EXPECT_TRUE(sawAImage.load(std::memory_order_relaxed));
  EXPECT_TRUE(sawBImage.load(std::memory_order_relaxed));
  EXPECT_FALSE(sawWriteAccess.load(std::memory_order_relaxed));
  editor::tests::CompareBitmapToBitmap(actualAtlas, expectedAtlas, "concurrent_atlas_external",
                                       editor::tests::PixelmatchIdentityParams());

  std::atomic<bool> sawElemFont = false;
  std::atomic<bool> sawElemWriteAccess = false;
  SVGDocument elemDoc;
  elemDoc = ParseWithExternalResources(
      kSourceA,
      std::make_unique<MapResourceLoader>(files,
                                          [&](std::string_view url) {
                                            if (elemDoc.handle()->currentThreadHasWriteAccess()) {
                                              sawElemWriteAccess.store(true,
                                                                       std::memory_order_relaxed);
                                            }
                                            if (url == "a.ttf") {
                                              sawElemFont.store(true, std::memory_order_relaxed);
                                            }
                                          }),
      ThreadingMode::ConcurrentDom);
  Renderer elemRenderer;
  const RendererImage image =
      elemRenderer.renderElement(elemDoc.querySelector("text").value(), Vector2i(40, 20));
  EXPECT_FALSE(image.empty());
  EXPECT_TRUE(sawElemFont.load(std::memory_order_relaxed));
  EXPECT_FALSE(sawElemWriteAccess.load(std::memory_order_relaxed));
}

TEST(RendererDrawAccessConcurrentTest, DrawLoadsFallbackExternalFontSourcesOutsideWriteAccess) {
  const std::vector<uint8_t> ahem = LoadAhemBytes();
  const std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"working.ttf", ahem},
  };
  const std::string sources[] = {
      "url(broken.ttf), url(working.ttf)",
      R"(url("data:font/ttf;base64,dGVzdA=="), url(working.ttf))",
  };
  for (const std::string& srcList : sources) {
    SCOPED_TRACE(srcList);
    const std::string svg =
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="40"><style>@font-face { font-family: Fallback; src: )" +
        srcList +
        R"(; }</style><text x="10" y="24" font-family="Fallback" font-size="16">AA</text></svg>)";
    SVGDocument reference = ParseWithExternalResources(
        svg, std::make_unique<MapResourceLoader>(files, [](std::string_view) {}),
        ThreadingMode::SingleThreaded);
    Renderer refRenderer;
    refRenderer.draw(reference);
    const RendererBitmap expected = refRenderer.takeSnapshot();

    std::atomic<bool> sawWorking = false;
    std::atomic<bool> sawWriteAccess = false;
    SVGDocument document;
    document =
        ParseWithExternalResources(svg,
                                   std::make_unique<MapResourceLoader>(
                                       files,
                                       [&](std::string_view url) {
                                         if (document.handle()->currentThreadHasWriteAccess()) {
                                           sawWriteAccess.store(true, std::memory_order_relaxed);
                                         }
                                         if (url == "working.ttf") {
                                           sawWorking.store(true, std::memory_order_relaxed);
                                         }
                                       }),
                                   ThreadingMode::ConcurrentDom);

    Renderer renderer;
    renderer.draw(document);
    EXPECT_TRUE(sawWorking.load(std::memory_order_relaxed))
        << "Expected fallback external font source working.ttf to load";
    EXPECT_FALSE(sawWriteAccess.load(std::memory_order_relaxed));
    editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), expected,
                                         "concurrent_fallback_font_source",
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST(RendererDrawAccessConcurrentTest, AtlasRenderReleasesMultipleDocumentWriteLocks) {
  auto makeDoc = [](std::string_view fragment) {
    SVGDocument document = instantiateSubtree(fragment, {}, Vector2i(16, 16));
    document.setThreadingMode(ThreadingMode::ConcurrentDom);
    return document;
  };
  std::array<SVGDocument, 3> docs = {
      makeDoc(R"(<rect width="16" height="16" fill="red"/>)"),
      makeDoc(R"(<rect width="16" height="16" fill="green"/>)"),
      makeDoc(R"(<rect width="16" height="16" fill="blue"/>)"),
  };
  const AtlasDocumentPlacement placements[] = {
      {&docs[0], Vector2i(0, 0)},
      {&docs[1], Vector2i(16, 0)},
      {&docs[2], Vector2i(32, 0)},
  };

  Renderer renderer;
  const RendererBitmap bitmap =
      RenderDocumentsToAtlasBitmap(renderer, placements, Vector2i(48, 16));
  EXPECT_FALSE(bitmap.empty());
  EXPECT_EQ(bitmap.dimensions, Vector2i(48, 16));
  for (std::size_t i = 0; i < docs.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_FALSE(docs[i].handle()->currentThreadHasWriteAccess());
    EXPECT_FALSE(docs[i].handle()->accessDiagnostics().writeLockHeld);
  }
}

namespace {

/// A document that uses other SVG files, and those files.
struct SvgFilesCase {
  std::string_view name;
  std::string_view fragment;
};

constexpr SvgFilesCase kSvgFilesCases[] = {
    {"Use", R"(<use href="icons.svg#icon"/>)"},
    {"TwoUsesOfOneFile", R"(<use href="icons.svg#icon"/><use href="icons.svg#other" x="20"/>)"},
    {"Image", R"(<image href="icons.svg" width="20" height="20"/>)"},
    {"ImageWithView", R"(<image href="icons.svg#half" width="20" height="20"/>)"},
    {"ImagesWithSeveralViews",
     R"svg(<image href="icons.svg#half" width="20" height="20"/>
        <image href="icons.svg#svgView(viewBox(0,0,5,5))" x="20" width="20" height="20"/>
        <image href="icons.svg" x="40" width="20" height="20"/>)svg"},
    {"ImageAndUse",
     R"(<image href="icons.svg" width="20" height="20"/><use href="icons.svg#icon" x="20"/>)"},
    {"DataUrl",
     R"svg(<image width="20" height="20" href="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'><rect width='6' height='10' fill='blue'/></svg>"/>)svg"},
    {"CompressedDataUrl",
     R"(<image width="20" height="20" href="data:image/svg+xml;base64,)"
     "H4sIAAAAAAAC/7MpLktXqMjNySu2Vc8oKSmw0tcvLy/XKzfWyy9K1zcyMDDQB6pQVyjPTCnJsFU3NFBX"
     "yEjNTM8oAbPtbIpSk0tgkmYocgppmTk5tupJOaWp6vp2NiBj7ABWJNtSbgAAAA=="
     R"("/>)"},
    {"FilterImage",
     R"svg(<filter id="f" x="0" y="0" width="1" height="1"><feImage href="icons.svg"/></filter>
        <rect width="20" height="20" filter="url(#f)"/>)svg"},
    {"NotSvg", R"(<image href="broken.svg" width="20" height="20"/><use href="broken.svg#a"/>)"},
    {"Missing", R"(<image href="none.svg" width="20" height="20"/><use href="none.svg#a"/>)"},
    {"AnimatedImageWithView",
     R"(<image width="20" height="20"><set attributeName="href" to="icons.svg#half"/></image>)"},
    {"AnimatedFilterImage",
     R"svg(<filter id="f" x="0" y="0" width="1" height="1">
          <feImage><set attributeName="href" to="icons.svg"/></feImage></filter>
        <rect width="20" height="20" filter="url(#f)"/>)svg"},
};

/// How a document was drawn.
struct SvgFilesResult {
  RendererBitmap bitmap;
  std::size_t parses = 0;  ///< See \ref ParsedFiles.
};

std::vector<uint8_t> ToBytes(std::string_view text) {
  return {text.begin(), text.end()};
}

/// Parse a document with \p fragment that can use the SVG files of \ref kSvgFilesCases.
SVGDocument ParseWithSvgFiles(std::string_view fragment, ThreadingMode mode) {
  const std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"icons.svg", ToBytes(R"(<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10">
           <view id="half" viewBox="0 0 5 10"/>
           <rect id="icon" width="10" height="10" fill="green"/>
           <rect id="other" x="2" width="5" height="5" fill="red"/>
         </svg>)")},
      {"broken.svg", ToBytes("<svg xmlns='http://www.w3.org/2000/svg'><rect</svg>")},
  };
  SVGDocument::Settings settings;
  settings.resourceLoader = std::make_unique<MapResourceLoader>(files, [](std::string_view) {});
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(
      std::string(R"(<svg xmlns="http://www.w3.org/2000/svg" width="60" height="20">)") +
          std::string(fragment) + "</svg>",
      warnings, parser::SVGParser::Options(), std::move(settings));
  EXPECT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed.result());
  document.setThreadingMode(mode);
  return document;
}

/// How often \p document parsed an SVG file. Each view of a file counts.
std::size_t ParsedFiles(const SVGDocument& document) {
  const DocumentReadAccess access = document.readAccess();
  const auto* cache = document.registry().ctx().find<components::SubDocumentCache>();
  return cache != nullptr ? cache->securityStats().parseAttempts : 0;
}

SvgFilesResult DrawSvgFilesCase(const SvgFilesCase& testCase, ThreadingMode mode,
                                const std::function<RendererBitmap(SVGDocument&)>& draw) {
  SVGDocument document = ParseWithSvgFiles(testCase.fragment, mode);
  SvgFilesResult result;
  result.bitmap = draw(document);
  EXPECT_FALSE(document.handle()->currentThreadHasAccess());
  result.parses = ParsedFiles(document);
  return result;
}

bool DrawsAnything(const RendererBitmap& bitmap) {
  return std::any_of(bitmap.pixels.begin(), bitmap.pixels.end(),
                     [](uint8_t value) { return value != 0; });
}

class RendererSvgFilesTest : public testing::TestWithParam<SvgFilesCase> {
protected:
  /// Expect that \p draw shows the same in both threading modes, with the same number of parsed
  /// files.
  static void ExpectSameInBothModes(const std::function<RendererBitmap(SVGDocument&)>& draw) {
    const SvgFilesResult expected =
        DrawSvgFilesCase(GetParam(), ThreadingMode::SingleThreaded, draw);
    const SvgFilesResult actual = DrawSvgFilesCase(GetParam(), ThreadingMode::ConcurrentDom, draw);
    const bool hasFile = GetParam().name != "Missing" &&
                         (!GetParam().name.ends_with("FilterImage") || BuildHasFilters());
    EXPECT_EQ(expected.parses != 0, hasFile);
    if (hasFile) {
      EXPECT_EQ(DrawsAnything(expected.bitmap), GetParam().name != "NotSvg");
    }
    EXPECT_EQ(actual.parses, expected.parses);
    editor::tests::CompareBitmapToBitmap(actual.bitmap, expected.bitmap,
                                         "svg_files_" + std::string(GetParam().name),
                                         editor::tests::PixelmatchIdentityParams());
  }
};

TEST_P(RendererSvgFilesTest, Draw) {
  ExpectSameInBothModes([](SVGDocument& document) {
    Renderer renderer;
    renderer.draw(document);
    return renderer.takeSnapshot();
  });
}

TEST_P(RendererSvgFilesTest, SecondDrawParsesNothing) {
  SVGDocument document = ParseWithSvgFiles(GetParam().fragment, ThreadingMode::ConcurrentDom);
  Renderer renderer;
  renderer.draw(document);
  const std::size_t parsesOfFirstDraw = ParsedFiles(document);
  renderer.draw(document);
  EXPECT_EQ(ParsedFiles(document), parsesOfFirstDraw);
}

TEST_P(RendererSvgFilesTest, DrawInterruptibly) {
  ExpectSameInBothModes([](SVGDocument& document) {
    RendererTinySkia backend;
    RendererDriver driver(backend);
    EXPECT_TRUE(driver.drawInterruptibly(document, RenderViewport{.size = Vector2d(60, 20)},
                                         Transform2d(), [] { return false; }));
    return backend.takeSnapshot();
  });
}

TEST_P(RendererSvgFilesTest, DrawWithViewport) {
  ExpectSameInBothModes([](SVGDocument& document) {
    RendererTinySkia backend;
    RendererDriver driver(backend);
    driver.draw(document, RenderViewport{.size = Vector2d(60, 20)}, Transform2d());
    return backend.takeSnapshot();
  });
}

TEST_P(RendererSvgFilesTest, Atlas) {
  ExpectSameInBothModes([](SVGDocument& document) {
    Renderer renderer;
    SVGDocument other = instantiateSubtree("", {}, Vector2i(20, 20));
    other.setThreadingMode(document.threadingMode());
    const AtlasDocumentPlacement placements[] = {{&other, Vector2i(0, 0)},
                                                 {&document, Vector2i(20, 0)}};
    return RenderDocumentsToAtlasBitmap(renderer, placements, Vector2i(80, 20));
  });
}

TEST_P(RendererSvgFilesTest, Warnings) {
  const auto drawWarnings = [](ThreadingMode mode) {
    SVGDocument document = ParseWithSvgFiles(GetParam().fragment, mode);
    Renderer renderer;
    ParseWarningSink warnings;
    renderer.draw(document, warnings);
    std::vector<std::string> reasons;
    for (const ParseDiagnostic& warning : warnings.warnings()) {
      reasons.emplace_back(std::string_view(warning.reason));
    }
    return reasons;
  };
  EXPECT_THAT(drawWarnings(ThreadingMode::ConcurrentDom),
              testing::UnorderedElementsAreArray(drawWarnings(ThreadingMode::SingleThreaded)));
}

INSTANTIATE_TEST_SUITE_P(Files, RendererSvgFilesTest, testing::ValuesIn(kSvgFilesCases),
                         [](const testing::TestParamInfo<SvgFilesCase>& info) {
                           return std::string(info.param.name);
                         });

}  // namespace

namespace {

/// An element whose `href` is animated, in a document that is drawn at several times.
struct AnimatedHrefCase {
  std::string_view name;
  std::string_view fragment;
  /// Times at which to draw, in order, and whether the drawing shows something then.
  std::vector<std::pair<double, bool>> frames;
};

const AnimatedHrefCase kAnimatedHrefCases[] = {
    {"FromTheStart",
     R"(<image width="20" height="20"><set attributeName="href" to="green.svg"/></image>)",
     {{0, true}}},
    {"BeginsLater",
     R"(<image width="20" height="20"><set attributeName="href" begin="1s" to="green.svg"/></image>)",
     {{0, false}, {1, true}}},
    {"SeveralValues",
     R"(<image href="green.svg" width="20" height="20">
          <animate attributeName="href" values="green.svg;blue.svg;pixels.png" dur="3s"/></image>)",
     {{0, true}, {1.5, true}, {2.5, true}, {3.5, true}}},
    {"AuthoredValueAfterTheEnd",
     R"(<image href="green.svg" width="20" height="20">
          <set attributeName="href" to="blue.svg" dur="1s"/></image>)",
     {{0, true}, {2, true}}},
    {"LastOneWins",
     R"(<image id="i" width="20" height="20"/>
        <set href="#i" attributeName="href" to="green.svg" begin="1s"/>
        <set href="#i" attributeName="href" to="blue.svg" begin="2s" dur="1s"/>)",
     {{1, true}, {2, true}, {3, true}}},
    {"XLinkHref",
     R"(<image xlink:href="green.svg" width="20" height="20">
          <set attributeName="xlink:href" to="blue.svg" begin="1s"/></image>)",
     {{0, true}, {1, true}}},
    {"Use",
     R"(<use href="green.svg#shape">
          <animate attributeName="href" values="green.svg#shape;blue.svg#shape" dur="2s"/></use>)",
     {{0, true}, {1.5, true}, {3, true}}},
    {"LocalUseThenFile",
     R"(<defs><rect id="local" width="20" height="20" fill="red"/></defs><use href="#local">
          <set attributeName="href" to="green.svg#shape" begin="1s"/></use>)",
     {{0, true}, {1, true}}},
    {"Missing",
     R"(<image width="20" height="20"><set attributeName="href" to="none.png"/></image>
        <use><set attributeName="href" to="none.svg#shape"/></use>)",
     {{0, false}, {1, false}}},
};

/// What the frames of an \ref AnimatedHrefCase showed, and which files they requested.
struct AnimatedHrefResult {
  std::vector<RendererBitmap> bitmaps;
  std::vector<std::string> requests;
  bool requestedUnderWriteAccess = false;
};

/// Parse a document with \p fragment that loads its files through \p onFetch.
SVGDocument ParseAnimatedHref(std::string_view fragment, ThreadingMode mode,
                              std::function<void(std::string_view)> onFetch) {
  const auto square = [](std::string_view color) {
    return ToBytes(R"(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">
        <rect id="shape" width="20" height="20" fill=")" +
                   std::string(color) + R"("/></svg>)");
  };
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"green.svg", square("green")},
      {"blue.svg", square("blue")},
      {"pixels.png", LoadTinyPngBytes()},
  };
  return ParseWithExternalResources(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
              width="20" height="20">)" +
          std::string(fragment) + "</svg>",
      std::make_unique<MapResourceLoader>(std::move(files), std::move(onFetch)), mode);
}

AnimatedHrefResult DrawAnimatedHref(const AnimatedHrefCase& testCase, ThreadingMode mode) {
  AnimatedHrefResult result;
  SVGDocument document;
  document = ParseAnimatedHref(testCase.fragment, mode, [&](std::string_view url) {
    result.requests.emplace_back(url);
    result.requestedUnderWriteAccess |= document.handle()->currentThreadHasWriteAccess();
  });
  Renderer renderer;
  for (const auto& [time, showsSomething] : testCase.frames) {
    SCOPED_TRACE(testing::Message() << "time " << time);
    document.setTime(time);
    renderer.draw(document);
    result.bitmaps.push_back(renderer.takeSnapshot());
    EXPECT_EQ(DrawsAnything(result.bitmaps.back()), showsSomething);
  }
  return result;
}

class RendererAnimatedHrefTest : public testing::TestWithParam<AnimatedHrefCase> {};

TEST_P(RendererAnimatedHrefTest, LoadsFilesOutsideWriteAccess) {
  const AnimatedHrefResult expected = DrawAnimatedHref(GetParam(), ThreadingMode::SingleThreaded);
  const AnimatedHrefResult actual = DrawAnimatedHref(GetParam(), ThreadingMode::ConcurrentDom);
  EXPECT_FALSE(actual.requestedUnderWriteAccess);
  EXPECT_THAT(actual.requests, testing::UnorderedElementsAreArray(expected.requests));
  ASSERT_THAT(actual.bitmaps, testing::SizeIs(expected.bitmaps.size()));
  for (std::size_t i = 0; i < expected.bitmaps.size(); ++i) {
    SCOPED_TRACE(testing::Message() << "frame " << i);
    editor::tests::CompareBitmapToBitmap(
        actual.bitmaps[i], expected.bitmaps[i],
        "animated_href_" + std::string(GetParam().name) + "_" + std::to_string(i),
        editor::tests::PixelmatchIdentityParams());
  }
}

INSTANTIATE_TEST_SUITE_P(Files, RendererAnimatedHrefTest, testing::ValuesIn(kAnimatedHrefCases),
                         [](const testing::TestParamInfo<AnimatedHrefCase>& info) {
                           return std::string(info.param.name);
                         });

}  // namespace

TEST(RendererDrawAccessConcurrentTest, MissingFileOfAnimatedHrefIsRequestedOnce) {
  constexpr std::string_view kFragment =
      R"(<image width="20" height="20"><animate attributeName="href" values="none.png;green.svg"
             dur="2s" repeatCount="indefinite"/></image>
         <use><set attributeName="href" to="none.svg#shape"/></use>)";
  std::vector<std::string> requests;
  SVGDocument document =
      ParseAnimatedHref(kFragment, ThreadingMode::ConcurrentDom,
                        [&](std::string_view url) { requests.emplace_back(url); });
  Renderer renderer;
  for (const double time : {0.0, 0.5, 1.0, 2.0, 3.0, 4.0}) {
    SCOPED_TRACE(testing::Message() << "time " << time);
    document.setTime(time);
    renderer.draw(document);
    renderer.draw(document);
    EXPECT_EQ(DrawsAnything(renderer.takeSnapshot()), time == 1.0 || time == 3.0);
  }
  EXPECT_THAT(requests, testing::UnorderedElementsAre("none.png", "none.svg", "green.svg"));
}

TEST(RendererDrawAccessConcurrentTest, FilesOfAnimatedHrefCountForTheLimit) {
  constexpr std::size_t kLimit = components::ResourceManagerContext::kMaximumResourceFetchAttempts;
  // The images without an animation leave three requests, and the animation chooses six files.
  constexpr std::size_t kLeft = 3;
  std::string fragment;
  for (std::size_t i = kLeft; i < kLimit; ++i) {
    fragment += "<image width=\"1\" height=\"1\" href=\"" + std::to_string(i) + ".png\"/>";
  }
  fragment += R"(<image width="20" height="20">
      <animate attributeName="href" values="a.png;b.png;c.png;d.png;e.png;f.png" dur="6s"/></image>)";
  std::vector<std::string> requests;
  SVGDocument document =
      ParseAnimatedHref(fragment, ThreadingMode::ConcurrentDom,
                        [&](std::string_view url) { requests.emplace_back(url); });
  Renderer renderer;
  for (const double time : {0.0, 1.0, 2.0, 3.0, 4.0, 5.0}) {
    document.setTime(time);
    renderer.draw(document);
  }
  ASSERT_THAT(requests, testing::SizeIs(kLimit));
  EXPECT_THAT(std::vector<std::string>(requests.end() - kLeft, requests.end()),
              testing::ElementsAre("a.png", "b.png", "c.png"));
}

namespace {

/// Five motion animations that exceed the per-frame geometry-work limit during preparation while
/// still letting reference prefetch resolve the timeline and load the animated file first.
std::string TooMuchAnimationWork() {
  constexpr std::size_t kPathBytes = 60000;
  static_assert(kPathBytes < components::AnimationResourceBudget::kMaximumPathValueBytes);
  const std::string path = "M0 0" + std::string(kPathBytes - 8, ' ') + "L1 1";
  std::string result;
  for (std::size_t i = 0; i <= components::AnimationResourceBudget::kMaximumGeometryWork;
       i += kPathBytes) {
    result += "<g><animateMotion dur=\"9s\" path=\"" + path + "\"/></g>";
  }
  return result;
}

bool WasAnimationBudgetRejected(const SVGDocument& document) {
  const DocumentReadAccess access = document.readAccess();
  const auto* budget = document.registry().ctx().find<components::AnimationResourceBudget>();
  return budget != nullptr && budget->rejected();
}

}  // namespace

/// The preparation refuses all animations here, after the files of the animated references loaded.
/// Outside a mask, the image falls back to its authored picture in both threading modes.
TEST(RendererDrawAccessConcurrentTest, ImageKeepsAuthoredPictureIfAnimationsExceedTheLimit) {
  constexpr std::string_view kAuthoredFragment =
      R"(<image href="green.svg" width="20" height="20"/>)";
  const std::string animatedFragment =
      R"(<image href="green.svg" width="20" height="20">
           <set attributeName="href" to="blue.svg"/></image>)" +
      TooMuchAnimationWork();

  SVGDocument authoredDoc =
      ParseAnimatedHref(kAuthoredFragment, ThreadingMode::SingleThreaded, [](std::string_view) {});
  Renderer authoredRenderer;
  authoredRenderer.draw(authoredDoc);
  const RendererBitmap expected = authoredRenderer.takeSnapshot();
  ASSERT_TRUE(DrawsAnything(expected)) << "authored green.svg image must draw";

  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    const std::string_view modeName =
        mode == ThreadingMode::ConcurrentDom ? "ConcurrentDom" : "SingleThreaded";
    SCOPED_TRACE(modeName);
    SVGDocument document = ParseAnimatedHref(animatedFragment, mode, [](std::string_view) {});
    Renderer renderer;
    renderer.draw(document);
    EXPECT_TRUE(WasAnimationBudgetRejected(document))
        << modeName << ": expected animation budget rejection";
    editor::tests::CompareBitmapToBitmap(
        renderer.takeSnapshot(), expected,
        "animated_href_over_animation_limit_" + std::string(modeName),
        editor::tests::PixelmatchIdentityParams());
  }
}

/// A mask whose animated image lost its animation to a frame limit hides the masked element in both
/// threading modes.
TEST(RendererDrawAccessConcurrentTest, MaskHidesElementIfAnimationsExceedTheLimit) {
  const std::string fragment =
      R"svg(<mask id="m"><image href="green.svg" width="20" height="20">
             <set attributeName="href" to="blue.svg"/></image></mask>
           <rect width="20" height="20" fill="red" mask="url(#m)"/>)svg" +
      TooMuchAnimationWork();

  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    const std::string_view modeName =
        mode == ThreadingMode::ConcurrentDom ? "ConcurrentDom" : "SingleThreaded";
    SCOPED_TRACE(modeName);
    SVGDocument document = ParseAnimatedHref(fragment, mode, [](std::string_view) {});
    Renderer renderer;
    renderer.draw(document);
    EXPECT_TRUE(WasAnimationBudgetRejected(document))
        << modeName << ": expected animation budget rejection";
    EXPECT_FALSE(DrawsAnything(renderer.takeSnapshot()))
        << modeName << ": masked element must be hidden when mask animations exceed the limit";
  }
}

/// A mask loses a part of its content while an animation names a file that a limit refuses, and has
/// it back when the animation ends. Without its mask, the element would show.
TEST(RendererDrawAccessConcurrentTest, MaskHidesItsElementOnlyWhileALimitRefusesTheAnimatedFile) {
  std::string files;
  for (std::size_t i = 1; i < components::ResourceManagerContext::kMaximumResourceFetchAttempts;
       ++i) {
    files += "<image width=\"1\" height=\"1\" href=\"" + std::to_string(i) + ".png\"/>";
  }
  constexpr std::string_view kContent = R"(<use href="green.svg#shape">
             <set attributeName="href" to="over.svg#shape" begin="1s" dur="1s"/></use>)";
  const std::string fragment =
      files + R"(<mask id="m"><rect width="20" height="20" fill="white"/>)" +
      std::string(kContent) +
      R"svg(</mask><rect width="20" height="20" fill="blue" mask="url(#m)"/>)svg";
  const AnimatedHrefCase testCase = {
      "Mask", fragment, {{0, true}, {1, false}, {1.5, false}, {2, true}}};
  const AnimatedHrefResult expected = DrawAnimatedHref(testCase, ThreadingMode::SingleThreaded);
  const AnimatedHrefResult actual = DrawAnimatedHref(testCase, ThreadingMode::ConcurrentDom);
  EXPECT_THAT(actual.requests, testing::UnorderedElementsAreArray(expected.requests));
  for (std::size_t i = 0; i < expected.bitmaps.size(); ++i) {
    SCOPED_TRACE(testing::Message() << "frame " << i);
    editor::tests::CompareBitmapToBitmap(actual.bitmaps[i], expected.bitmaps[i],
                                         "animated_href_refused_in_mask_" + std::to_string(i),
                                         editor::tests::PixelmatchIdentityParams());
  }
}

namespace {

constexpr std::string_view kGreenSvgUrl =
    "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='9' height='9'%3E%3Crect "
    "width='9' height='9' fill='green'/%3E%3C/svg%3E";
constexpr std::string_view kBlueSvgUrl =
    "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='9' height='9'%3E%3Crect "
    "width='9' height='9' fill='blue'/%3E%3C/svg%3E";

/// A document with two images. The first shows \p first and the second \p second in every even
/// second, and the other way round in every odd one.
std::string TwoAnimatedImages(std::string_view first, std::string_view second) {
  const auto image = [](int x, std::string_view from, std::string_view to) {
    return "<image x=\"" + std::to_string(x) +
           "\" width=\"20\" height=\"20\"><animate attributeName=\"href\" calcMode=\"discrete\" "
           "dur=\"2s\" repeatCount=\"indefinite\" from=\"" +
           std::string(from) + "\" to=\"" + std::string(to) + "\"/></image>";
  };
  return R"(<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">)" +
         image(0, first, second) + image(20, second, first) + "</svg>";
}

std::string TwoImages(std::string_view first, std::string_view second) {
  return R"(<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">)"
         "<image width=\"20\" height=\"20\" href=\"" +
         std::string(first) + "\"/><image x=\"20\" width=\"20\" height=\"20\" href=\"" +
         std::string(second) + "\"/></svg>";
}

/// Parse \p source in `SecureAnimated` mode, which loads no files.
SVGDocument ParseSecureAnimated(std::string_view source, ThreadingMode mode) {
  SVGDocument::Settings settings;
  settings.processingMode = ProcessingMode::SecureAnimated;
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(source, warnings, parser::SVGParser::Options(),
                                            std::move(settings));
  EXPECT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed.result());
  document.setThreadingMode(mode);
  return document;
}

/// Counts the pictures that the images of a document load.
class PictureLoadCounter {
public:
  explicit PictureLoadCounter(SVGDocument& document) {
    const DocumentWriteAccess access = document.writeAccess();
    Registry& registry = access.registry();
    registry.on_construct<components::LoadedImageComponent>().connect<&PictureLoadCounter::onLoad>(
        this);
    registry.on_construct<components::LoadedSVGImageComponent>()
        .connect<&PictureLoadCounter::onLoad>(this);
  }

  PictureLoadCounter(const PictureLoadCounter&) = delete;
  PictureLoadCounter& operator=(const PictureLoadCounter&) = delete;

  /// Returns the number of pictures loaded since the last call.
  int take() { return std::exchange(count_, 0); }

private:
  void onLoad(Registry& /*registry*/, Entity /*entity*/) { ++count_; }

  int count_ = 0;
};

}  // namespace

/// A secure mode keeps no picture of an earlier frame. Each frame still loads its two pictures only
/// once, because each load counts for the limit of all resources.
TEST(RendererDrawAccessConcurrentTest, SecureAnimatedHrefLoadsDataUrlsOnceInEveryFrame) {
  const std::string png = "data:image/png;base64," + std::string(kTinyPngBase64);
  for (const std::string_view second : {kBlueSvgUrl, std::string_view(png)}) {
    SCOPED_TRACE(second);
    SVGDocument document =
        ParseSecureAnimated(TwoAnimatedImages(kGreenSvgUrl, second), ThreadingMode::ConcurrentDom);
    PictureLoadCounter loads(document);
    Renderer renderer;
    for (const double time : {0.5, 1.5, 2.5, 3.5}) {
      SCOPED_TRACE(testing::Message() << "time " << time);
      const bool isSwapped = time == 1.5 || time == 3.5;
      SVGDocument expected = ParseSecureAnimated(
          isSwapped ? TwoImages(second, kGreenSvgUrl) : TwoImages(kGreenSvgUrl, second),
          ThreadingMode::SingleThreaded);
      Renderer expectedRenderer;
      expectedRenderer.draw(expected);

      document.setTime(time);
      renderer.draw(document);
      editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), expectedRenderer.takeSnapshot(),
                                           "secure_animated_href_" + std::to_string(time),
                                           editor::tests::PixelmatchIdentityParams());
      EXPECT_EQ(loads.take(), 2);
    }
  }
}

TEST(RendererDrawAccessConcurrentTest, CancelledLoadOfAnimatedHrefKeepsTheAuthoredOne) {
  constexpr std::string_view kFragment =
      R"(<image href="green.svg" width="20" height="20">
           <set attributeName="href" to="blue.svg" begin="1s"/></image>)";
  bool cancel = false;
  SVGDocument document =
      ParseAnimatedHref(kFragment, ThreadingMode::ConcurrentDom,
                        [&](std::string_view url) { cancel = url == "blue.svg"; });
  RendererTinySkia backend;
  RendererDriver driver(backend);
  const auto draw = [&](double time) {
    document.setTime(time);
    return driver.drawInterruptibly(document, RenderViewport{.size = Vector2d(20, 20)},
                                    Transform2d(), [&] { return cancel; });
  };
  EXPECT_TRUE(draw(0));
  const RendererBitmap authored = backend.takeSnapshot();
  EXPECT_TRUE(DrawsAnything(authored));

  EXPECT_FALSE(draw(1));
  EXPECT_TRUE(cancel);
  cancel = false;
  EXPECT_TRUE(draw(0));
  editor::tests::CompareBitmapToBitmap(backend.takeSnapshot(), authored,
                                       "animated_href_after_cancelled_draw",
                                       editor::tests::PixelmatchIdentityParams());
}

namespace {

/// Ways a draw at time 1 can stop or fail after animated references are applied for loading.
enum class AnimatedHrefEarlyExit {
  CancelAtTopOfLoop,
  CancelledLoad,
  LoaderFails,
  RequestLimit,
  PreparationCancelled,
  RenderTreeCancelled,
};

struct AnimatedHrefEarlyExitCase {
  std::string_view name;
  AnimatedHrefEarlyExit way;
  bool firstDrawAtOneCompletes = false;
  bool secondDrawAtOneRequestsBlue = false;
  bool secondDrawAtOneShowsAnimated = true;
};

constexpr AnimatedHrefEarlyExitCase kAnimatedHrefEarlyExitCases[] = {
    {"CancelAtTopOfLoop", AnimatedHrefEarlyExit::CancelAtTopOfLoop, false, false, true},
    {"CancelledLoad", AnimatedHrefEarlyExit::CancelledLoad, false, true, true},
    {"LoaderFails", AnimatedHrefEarlyExit::LoaderFails, true, false, false},
    {"RequestLimit", AnimatedHrefEarlyExit::RequestLimit, true, false, false},
    {"PreparationCancelled", AnimatedHrefEarlyExit::PreparationCancelled, false, false, true},
    {"RenderTreeCancelled", AnimatedHrefEarlyExit::RenderTreeCancelled, false, false, true},
};

/// Build the SVG fragment for an \ref AnimatedHrefEarlyExit case.
std::string AnimatedHrefEarlyExitFragment(AnimatedHrefEarlyExit way) {
  std::string fragment;
  if (way == AnimatedHrefEarlyExit::RequestLimit) {
    for (std::size_t i = 1; i < components::ResourceManagerContext::kMaximumResourceFetchAttempts;
         ++i) {
      fragment += "<image width=\"1\" height=\"1\" href=\"" + std::to_string(i) + ".png\"/>";
    }
  }
  fragment += R"(<g id="styled" fill="red"><set attributeName="fill" to="blue" begin="1s"/></g>
         <image id="picture" href="green.svg" width="20" height="20">
           <set attributeName="href" to="blue.svg" begin="1s"/></image>)";
  return fragment;
}

/// Parse an \ref AnimatedHrefEarlyExit document; omits `blue.svg` when the loader should fail it.
SVGDocument ParseAnimatedHrefEarlyExit(AnimatedHrefEarlyExit way,
                                       std::function<void(std::string_view)> onFetch) {
  const auto square = [](std::string_view color) {
    return ToBytes(R"(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">
        <rect id="shape" width="20" height="20" fill=")" +
                   std::string(color) + R"("/></svg>)");
  };
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files = {
      {"green.svg", square("green")},
  };
  if (way != AnimatedHrefEarlyExit::LoaderFails) {
    files.emplace_back("blue.svg", square("blue"));
  }
  return ParseWithExternalResources(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">)" +
          AnimatedHrefEarlyExitFragment(way) + "</svg>",
      std::make_unique<MapResourceLoader>(std::move(files), std::move(onFetch)),
      ThreadingMode::ConcurrentDom);
}

/// Cancellation predicate active only during the first draw at time 1 for \ref way.
struct EarlyExitCancelState {
  AnimatedHrefEarlyExit way;
  Entity picture = entt::null;
  bool active = false;
  bool fetchedBlue = false;
  int checksAfterBlue = 0;
  bool cancelledAtStage = false;

  void onFetch(std::string_view url) {
    if (active && url == "blue.svg") {
      fetchedBlue = true;
    }
  }

  bool shouldCancelPreparation(const SVGDocument& document, bool expectedNeedsFullRebuild) {
    if (!document.handle()->currentThreadHasWriteAccess()) {
      return false;
    }
    const Registry& registry = document.registry();
    const auto* image = registry.try_get<components::ImageComponent>(picture);
    const auto* renderState = registry.ctx().find<components::RenderTreeState>();
    if (image != nullptr && image->href == "blue.svg" && renderState != nullptr &&
        renderState->needsFullRebuild == expectedNeedsFullRebuild) {
      cancelledAtStage = true;
      return true;
    }
    return false;
  }

  bool shouldCancel(const SVGDocument& document) {
    if (!active) {
      return false;
    }
    switch (way) {
      case AnimatedHrefEarlyExit::CancelledLoad: return fetchedBlue;
      case AnimatedHrefEarlyExit::CancelAtTopOfLoop: return fetchedBlue && ++checksAfterBlue >= 2;
      case AnimatedHrefEarlyExit::PreparationCancelled:
        return shouldCancelPreparation(document, /*expectedNeedsFullRebuild=*/true);
      case AnimatedHrefEarlyExit::RenderTreeCancelled:
        return shouldCancelPreparation(document, /*expectedNeedsFullRebuild=*/false);
      case AnimatedHrefEarlyExit::LoaderFails:
      case AnimatedHrefEarlyExit::RequestLimit: return false;
    }
    return false;
  }
};

void ExpectAuthoredStateAfterEarlyExit(const AnimatedHrefEarlyExitCase& testCase,
                                       const EarlyExitCancelState& cancelState,
                                       const SVGDocument& document, const SVGElement& picture,
                                       const SVGElement& styled) {
  if (testCase.way == AnimatedHrefEarlyExit::CancelAtTopOfLoop) {
    EXPECT_EQ(cancelState.checksAfterBlue, 2)
        << testCase.name << ": expected cancellation at top of prefetch loop after fetch";
  }
  if (testCase.way == AnimatedHrefEarlyExit::PreparationCancelled ||
      testCase.way == AnimatedHrefEarlyExit::RenderTreeCancelled) {
    EXPECT_TRUE(cancelState.cancelledAtStage)
        << testCase.name << ": expected cancellation at the targeted preparation stage";
  }
  {
    const DocumentReadAccess access = document.readAccess();
    const auto* image = access.registry().try_get<components::ImageComponent>(picture.entity());
    ASSERT_THAT(image, testing::NotNull())
        << testCase.name << ": picture element must keep ImageComponent";
    EXPECT_EQ(image->href, "green.svg")
        << testCase.name << ": early exit must restore authored ImageComponent.href";
  }
  EXPECT_THAT(styled.getComputedStyle().fill.get(),
              testing::Optional(PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)))))
      << testCase.name << ": early exit must restore authored CSS fill";
}

RendererBitmap DrawAnimatedHrefReference(std::string_view href) {
  SVGDocument reference =
      ParseAnimatedHref("<image href=\"" + std::string(href) + "\" width=\"20\" height=\"20\"/>",
                        ThreadingMode::SingleThreaded, [](std::string_view) {});
  RendererTinySkia backend;
  RendererDriver driver(backend);
  driver.draw(reference, RenderViewport{.size = Vector2d(20, 20)}, Transform2d());
  return backend.takeSnapshot();
}

class RendererAnimatedHrefEarlyExitTest : public testing::TestWithParam<AnimatedHrefEarlyExitCase> {
};

TEST_P(RendererAnimatedHrefEarlyExitTest, KeepsAuthoredReferencesForNextDraw) {
  const AnimatedHrefEarlyExitCase& testCase = GetParam();
  SCOPED_TRACE(testCase.name);

  std::vector<std::string> requests;
  EarlyExitCancelState cancelState{.way = testCase.way};
  SVGDocument document = ParseAnimatedHrefEarlyExit(testCase.way, [&](std::string_view url) {
    requests.emplace_back(url);
    cancelState.onFetch(url);
  });
  const std::optional<SVGElement> picture = document.querySelector("#picture");
  const std::optional<SVGElement> styled = document.querySelector("#styled");
  ASSERT_THAT(picture, testing::Ne(std::nullopt)) << testCase.name << ": #picture must exist";
  ASSERT_THAT(styled, testing::Ne(std::nullopt)) << testCase.name << ": #styled must exist";
  cancelState.picture = picture->entity();

  RendererTinySkia backend;
  RendererDriver driver(backend);
  const auto draw = [&](double time) {
    document.setTime(time);
    return driver.drawInterruptibly(document, RenderViewport{.size = Vector2d(20, 20)},
                                    Transform2d(),
                                    [&] { return cancelState.shouldCancel(document); });
  };

  ASSERT_TRUE(draw(0)) << testCase.name << ": initial draw at time 0 must complete";
  const RendererBitmap authored = backend.takeSnapshot();
  ASSERT_TRUE(DrawsAnything(authored)) << testCase.name << ": authored picture must draw";

  requests.clear();
  cancelState.active = true;
  EXPECT_EQ(draw(1), testCase.firstDrawAtOneCompletes)
      << testCase.name << ": first draw at time 1 completion";
  cancelState.active = false;
  if (!testCase.firstDrawAtOneCompletes) {
    ExpectAuthoredStateAfterEarlyExit(testCase, cancelState, document, *picture, *styled);
  }

  requests.clear();
  ASSERT_TRUE(draw(0)) << testCase.name << ": follow-up draw at time 0 must complete";
  EXPECT_THAT(requests, testing::IsEmpty())
      << testCase.name << ": follow-up draw at time 0 must not request animated files";
  editor::tests::CompareBitmapToBitmap(backend.takeSnapshot(), authored,
                                       "animated_href_early_exit_" + std::string(testCase.name),
                                       editor::tests::PixelmatchIdentityParams());

  requests.clear();
  ASSERT_TRUE(draw(1)) << testCase.name << ": second draw at time 1 must complete";
  if (testCase.secondDrawAtOneRequestsBlue) {
    EXPECT_THAT(requests, testing::ElementsAre("blue.svg"))
        << testCase.name << ": second draw at time 1 must request blue.svg again";
  } else {
    EXPECT_THAT(requests, testing::IsEmpty())
        << testCase.name << ": second draw at time 1 must not request blue.svg again";
  }
  if (testCase.secondDrawAtOneShowsAnimated) {
    editor::tests::CompareBitmapToBitmap(
        backend.takeSnapshot(), DrawAnimatedHrefReference("blue.svg"),
        "animated_href_early_exit_second_draw_" + std::string(testCase.name),
        editor::tests::PixelmatchIdentityParams());
  } else {
    EXPECT_FALSE(DrawsAnything(backend.takeSnapshot()))
        << testCase.name << ": second draw at time 1 must draw nothing when blue.svg failed";
  }
}

INSTANTIATE_TEST_SUITE_P(WaysOut, RendererAnimatedHrefEarlyExitTest,
                         testing::ValuesIn(kAnimatedHrefEarlyExitCases),
                         [](const testing::TestParamInfo<AnimatedHrefEarlyExitCase>& info) {
                           return std::string(info.param.name);
                         });

}  // namespace

TEST(RendererDrawAccessConcurrentTest, SeveralThreadsDrawAnimatedHref) {
  constexpr int kThreads = 4;
  constexpr std::string_view kFragment =
      R"(<image width="10" height="20"><set attributeName="href" to="green.svg"/></image>
         <use x="10"><set attributeName="href" to="blue.svg#shape"/></use>)";
  const auto draw = [](SVGDocument& document) {
    Renderer renderer;
    renderer.draw(document);
    return renderer.takeSnapshot();
  };
  SVGDocument expectedDocument =
      ParseAnimatedHref(kFragment, ThreadingMode::SingleThreaded, [](std::string_view) {});
  const RendererBitmap expected = draw(expectedDocument);
  EXPECT_TRUE(DrawsAnything(expected));

  // The first request of each thread waits for the other threads, so all of them load at once.
  std::latch loading(kThreads);
  std::atomic<int> requests = 0;
  SVGDocument document =
      ParseAnimatedHref(kFragment, ThreadingMode::ConcurrentDom, [&](std::string_view) {
        if (requests.fetch_add(1, std::memory_order_relaxed) < kThreads) {
          loading.arrive_and_wait();
        }
      });
  std::latch started(kThreads);
  std::array<RendererBitmap, kThreads> bitmaps;
  std::vector<std::thread> threads;
  for (RendererBitmap& bitmap : bitmaps) {
    threads.emplace_back([&] {
      started.arrive_and_wait();
      bitmap = draw(document);
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  for (const RendererBitmap& bitmap : bitmaps) {
    editor::tests::CompareBitmapToBitmap(bitmap, expected, "animated_href_threads",
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST(RendererDrawAccessConcurrentTest, RenderElementWithSvgFile) {
  const SvgFilesCase testCase = {
      "Element",
      R"(<rect width="5" height="20"/><image href="icons.svg" x="5" width="20" height="20"/>)"};
  const auto draw = [](SVGDocument& document) {
    Renderer renderer;
    return renderer.renderElement(document.svgElement(), Vector2i(60, 20)).bitmap();
  };
  const SvgFilesResult expected = DrawSvgFilesCase(testCase, ThreadingMode::SingleThreaded, draw);
  const SvgFilesResult actual = DrawSvgFilesCase(testCase, ThreadingMode::ConcurrentDom, draw);
  EXPECT_EQ(expected.parses, 1);
  EXPECT_EQ(actual.parses, 1);
  editor::tests::CompareBitmapToBitmap(actual.bitmap, expected.bitmap, "svg_files_element",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(RendererDrawAccessConcurrentTest, SvgFilesAreParsedAsOftenAsTheLimitsAllow) {
  for (const std::string_view view : {"", "#view"}) {
    SCOPED_TRACE(view);
    std::string fragment;
    for (int i = 0; i < 100; ++i) {
      fragment +=
          "<image width='1' height='1' href=\"data:image/svg+xml,<svg xmlns='http://"
          "www.w3.org/2000/svg' width='1' height='1' id='image" +
          std::to_string(i) + "'><view id='view'/></svg>" + std::string(view) + "\"/>";
    }
    const auto countParses = [&](ThreadingMode mode) {
      SVGDocument document = ParseWithSvgFiles(fragment, mode);
      Renderer renderer;
      renderer.draw(document);
      return ParsedFiles(document);
    };
    const std::size_t expected = countParses(ThreadingMode::SingleThreaded);
    EXPECT_GT(expected, 1);
    EXPECT_LT(expected, 100);
    EXPECT_EQ(countParses(ThreadingMode::ConcurrentDom), expected);
  }
}

TEST(RendererDrawAccessConcurrentTest, SeveralThreadsDrawSvgFiles) {
  // Threads that each parse every file would go over the limit of 128 attempts.
  constexpr int kThreads = 4;
  std::string fragment;
  for (int i = 0; i < 60; ++i) {
    fragment += "<image x='" + std::to_string(i) +
                "' width='1' height='20' href=\"data:image/svg+xml,<svg xmlns='http://www.w3.org/"
                "2000/svg' width='1' height='20'><rect width='1' height='20' fill='rgb(" +
                std::to_string(i) + ",128,0)'/></svg>\"/>";
  }
  const auto draw = [](SVGDocument& document) {
    Renderer renderer;
    renderer.draw(document);
    return renderer.takeSnapshot();
  };
  SVGDocument expectedDocument = ParseWithSvgFiles(fragment, ThreadingMode::SingleThreaded);
  const RendererBitmap expected = draw(expectedDocument);
  EXPECT_TRUE(DrawsAnything(expected));

  SVGDocument document = ParseWithSvgFiles(fragment, ThreadingMode::ConcurrentDom);
  std::latch started(kThreads);
  std::array<RendererBitmap, kThreads> bitmaps;
  std::vector<std::thread> threads;
  for (RendererBitmap& bitmap : bitmaps) {
    threads.emplace_back([&] {
      started.arrive_and_wait();
      bitmap = draw(document);
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  EXPECT_EQ(ParsedFiles(document), 60u);
  for (const RendererBitmap& bitmap : bitmaps) {
    editor::tests::CompareBitmapToBitmap(bitmap, expected, "svg_files_threads",
                                         editor::tests::PixelmatchIdentityParams());
  }
}

}  // namespace
}  // namespace donner::svg
