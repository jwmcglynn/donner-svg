#include "donner/engine/assets/AssetDatabase.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace donner::engine {
namespace {

class TempProject {
public:
  explicit TempProject(std::string_view suffix)
      : root_(std::filesystem::path(testing::TempDir()) /
              ("engine_assets_" + std::string(suffix))) {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
    std::filesystem::create_directories(root_, ec);
  }

  ~TempProject() {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  const std::filesystem::path& root() const { return root_; }

  void writeFile(std::string_view relPath, std::string_view content) const {
    const std::filesystem::path full = root_ / relPath;
    std::error_code ec;
    std::filesystem::create_directories(full.parent_path(), ec);
    std::ofstream out(full, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open()) << full;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    ASSERT_TRUE(out.good());
  }

private:
  std::filesystem::path root_;
};

}  // namespace

TEST(AssetDatabaseTest, ImportsAllSupportedTypesWithStableMetaIds) {
  TempProject project("all_types");
  project.writeFile("art/hero.svg", "<svg/>");
  project.writeFile("models/rock.glb", "glTF");
  project.writeFile("sfx/jump.wav", "RIFF");
  project.writeFile("rigs/hero.rig.svg", "<svg/>");
  project.writeFile("fx/snow.particles.json", "{}");
  project.writeFile("levels/l1.scene.json", "{\"version\":1}");
  project.writeFile("prefabs/tree.prefab.svg", "<svg/>");
  project.writeFile("notes/readme.txt", "ignored");

  ParseResult<AssetDatabase> maybeDb = AssetDatabase::Open(project.root());
  ASSERT_FALSE(maybeDb.hasError()) << maybeDb.error();
  AssetDatabase& db = maybeDb.result();

  ParseResult<std::vector<AssetChange>> firstRefresh = db.refresh();
  ASSERT_FALSE(firstRefresh.hasError()) << firstRefresh.error();
  EXPECT_EQ(db.size(), 7u);
  EXPECT_EQ(firstRefresh.result().size(), 7u);

  EXPECT_EQ(db.listByType(AssetType::Svg).size(), 1u);
  EXPECT_EQ(db.listByType(AssetType::Gltf).size(), 1u);
  EXPECT_EQ(db.listByType(AssetType::Audio).size(), 1u);
  EXPECT_EQ(db.listByType(AssetType::Rig).size(), 1u);
  EXPECT_EQ(db.listByType(AssetType::Particles).size(), 1u);
  EXPECT_EQ(db.listByType(AssetType::Scene).size(), 1u);
  EXPECT_EQ(db.listByType(AssetType::Prefab).size(), 1u);

  // Sidecar .meta.json was created next to each asset.
  const std::optional<AssetRecord> hero = db.findByPath("art/hero.svg");
  ASSERT_TRUE(hero.has_value());
  EXPECT_TRUE(hero->id.isValid());
  EXPECT_EQ(hero->type, AssetType::Svg);
  EXPECT_TRUE(std::filesystem::exists(project.root() / "art/hero.svg.meta.json"));
  EXPECT_EQ(db.findById(hero->id), hero);

  // Read bytes by ID and by path.
  const ParseResult<std::string> bytesById = db.readBytes(hero->id);
  ASSERT_FALSE(bytesById.hasError()) << bytesById.error();
  EXPECT_EQ(bytesById.result(), "<svg/>");

  const ParseResult<std::string> bytesByPath = db.readBytesByPath("art/hero.svg");
  ASSERT_FALSE(bytesByPath.hasError());
  EXPECT_EQ(bytesByPath.result(), "<svg/>");

  // Reopening in a new AssetDatabase preserves the exact same IDs from .meta.json.
  ParseResult<AssetDatabase> reopened = AssetDatabase::Open(project.root());
  ASSERT_FALSE(reopened.hasError());
  ASSERT_FALSE(reopened.result().refresh().hasError());
  const std::optional<AssetRecord> heroAgain = reopened.result().findByPath("art/hero.svg");
  ASSERT_TRUE(heroAgain.has_value());
  EXPECT_EQ(heroAgain->id, hero->id);
}

TEST(AssetDatabaseTest, DetectsAddModifyMoveAndRemoveAndNotifiesListeners) {
  TempProject project("changes");
  project.writeFile("sprites/a.svg", "<svg id='1'/>");

  AssetDatabase db = AssetDatabase::Open(project.root()).result();
  std::vector<AssetChange> observed;
  const uint64_t listenerId = db.addChangeListener([&](const std::vector<AssetChange>& changes) {
    observed.insert(observed.end(), changes.begin(), changes.end());
  });

  // Initial scan -> Added.
  ASSERT_FALSE(db.refresh().hasError());
  ASSERT_EQ(observed.size(), 1u);
  EXPECT_EQ(observed[0].kind, AssetChangeKind::Added);
  const AssetId idA = observed[0].id;
  observed.clear();

  // Second scan with no changes -> no notifications.
  ASSERT_FALSE(db.refresh().hasError());
  EXPECT_TRUE(observed.empty());

  // Modify bytes -> Modified.
  project.writeFile("sprites/a.svg", "<svg id='2'/>");
  ASSERT_FALSE(db.refresh().hasError());
  ASSERT_EQ(observed.size(), 1u);
  EXPECT_EQ(observed[0].kind, AssetChangeKind::Modified);
  EXPECT_EQ(observed[0].id, idA);
  observed.clear();

  // Move asset + sidecar -> Moved with same stable ID.
  std::filesystem::create_directories(project.root() / "moved");
  std::filesystem::rename(project.root() / "sprites/a.svg", project.root() / "moved/b.svg");
  std::filesystem::rename(project.root() / "sprites/a.svg.meta.json",
                          project.root() / "moved/b.svg.meta.json");
  ASSERT_FALSE(db.refresh().hasError());
  ASSERT_EQ(observed.size(), 1u);
  EXPECT_EQ(observed[0].kind, AssetChangeKind::Moved);
  EXPECT_EQ(observed[0].id, idA);
  EXPECT_EQ(observed[0].previousRelativePath, "sprites/a.svg");
  EXPECT_EQ(observed[0].relativePath, "moved/b.svg");
  EXPECT_EQ(db.findByPath("sprites/a.svg"), std::nullopt);
  ASSERT_TRUE(db.findByPath("moved/b.svg").has_value());
  EXPECT_EQ(db.findById(idA)->relativePath, "moved/b.svg");
  observed.clear();

  // Delete file -> Removed.
  std::filesystem::remove(project.root() / "moved/b.svg");
  std::filesystem::remove(project.root() / "moved/b.svg.meta.json");
  ASSERT_FALSE(db.refresh().hasError());
  ASSERT_EQ(observed.size(), 1u);
  EXPECT_EQ(observed[0].kind, AssetChangeKind::Removed);
  EXPECT_EQ(observed[0].id, idA);
  observed.clear();

  // Unsubscribe stops notifications.
  db.removeChangeListener(listenerId);
  project.writeFile("sprites/c.svg", "<svg/>");
  ASSERT_FALSE(db.refresh().hasError());
  EXPECT_TRUE(observed.empty());
}

TEST(AssetDatabaseTest, RefusesPathsOutsideProjectAndEscapingSymlinks) {
  TempProject project("sandbox");
  TempProject outside("outside");
  project.writeFile("ok.svg", "<svg/>");
  outside.writeFile("secret.svg", "<svg>secret</svg>");

  AssetDatabase db = AssetDatabase::Open(project.root()).result();
  ASSERT_FALSE(db.refresh().hasError());

  // Traversal, absolute paths, URL schemes, and empty paths are refused.
  EXPECT_TRUE(db.resolvePath("").hasError());
  EXPECT_TRUE(db.resolvePath("../outside/secret.svg").hasError());
  EXPECT_TRUE(db.resolvePath("sub/../../outside/secret.svg").hasError());
  EXPECT_TRUE(db.resolvePath("/etc/passwd").hasError());
  EXPECT_TRUE(db.resolvePath(outside.root().string() + "/secret.svg").hasError());
  EXPECT_TRUE(db.resolvePath("file:///etc/passwd").hasError());
  EXPECT_TRUE(db.resolvePath("https://example.com/a.svg").hasError());
  EXPECT_TRUE(db.readBytesByPath("../outside/secret.svg").hasError());
  EXPECT_TRUE(db.importFile("../outside/secret.svg").hasError());
  EXPECT_EQ(db.findByPath("../outside/secret.svg"), std::nullopt);

  // Symlink inside the project pointing outside is refused both on direct access and refresh.
  std::error_code ec;
  std::filesystem::create_symlink(outside.root() / "secret.svg", project.root() / "escape.svg", ec);
  if (!ec) {
    EXPECT_TRUE(db.resolvePath("escape.svg").hasError());
    EXPECT_TRUE(db.readBytesByPath("escape.svg").hasError());
    EXPECT_TRUE(db.importFile("escape.svg").hasError());
    EXPECT_TRUE(db.refresh().hasError());
  }
}

TEST(AssetDatabaseTest, RefusesMalformedMetaDuplicateIdsAndOversizedFiles) {
  // Malformed .meta.json refused rather than silently repaired.
  {
    TempProject project("bad_meta");
    project.writeFile("a.svg", "<svg/>");
    project.writeFile("a.svg.meta.json", "{ not json");
    AssetDatabase db = AssetDatabase::Open(project.root()).result();
    EXPECT_TRUE(db.refresh().hasError());
  }

  // Duplicate IDs across two assets refused.
  {
    TempProject project("dup_id");
    project.writeFile("a.svg", "<svg/>");
    project.writeFile("b.svg", "<svg/>");
    constexpr std::string_view kMeta =
        "{\"id\":\"0123456789abcdef\",\"type\":\"svg\",\"version\":1}\n";
    project.writeFile("a.svg.meta.json", kMeta);
    project.writeFile("b.svg.meta.json", kMeta);
    AssetDatabase db = AssetDatabase::Open(project.root()).result();
    EXPECT_TRUE(db.refresh().hasError());
  }

  // File size limit enforced before reading.
  {
    TempProject project("oversize");
    project.writeFile("big.svg", std::string(200, 'x'));
    AssetLimits limits;
    limits.maxFileBytes = 64;
    AssetDatabase db = AssetDatabase::Open(project.root(), limits).result();
    EXPECT_TRUE(db.refresh().hasError());
    EXPECT_TRUE(db.readBytesByPath("big.svg").hasError());
  }
}

TEST(AssetDatabaseTest, ImportExplicitTypeAndForget) {
  TempProject project("explicit");
  project.writeFile("custom/data.bin", "1234");

  AssetDatabase db = AssetDatabase::Open(project.root()).result();
  EXPECT_TRUE(db.importFile("custom/data.bin").hasError());
  const ParseResult<AssetRecord> imported = db.importFile("custom/data.bin", AssetType::Audio);
  ASSERT_FALSE(imported.hasError()) << imported.error();
  EXPECT_EQ(imported.result().type, AssetType::Audio);
  EXPECT_TRUE(db.findById(imported.result().id).has_value());

  EXPECT_TRUE(db.forget(imported.result().id));
  EXPECT_FALSE(db.forget(imported.result().id));
  EXPECT_FALSE(db.findById(imported.result().id).has_value());
}

}  // namespace donner::engine
