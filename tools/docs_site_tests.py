"""Source identity, composition integrity and legacy-link regression coverage."""
import contextlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
import unittest
from unittest import mock

from tools import docs_site as site


class BuildDocsTest(unittest.TestCase):
    def build(self, git=None, coverage=False):
        """Runs build_docs.sh in a small tree, with stand-ins for Doxygen and unzip."""
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "tools").mkdir()
            shutil.copy(Path(__file__).parent / "build_docs.sh", root / "tools")
            for name, command in (("doxygen.sh", "mkdir -p generated-doxygen/html"),
                                  ("unzip", 'mkdir "$4/coverage"')):
                (root / "tools" / name).write_text(f"#!/bin/bash\n{command}\n")
                (root / "tools" / name).chmod(0o755)
            if git == "directory":
                (root / ".git").mkdir()
            elif git == "file":
                (root / ".git").write_text("gitdir: elsewhere\n")
            if coverage:
                (root / "docs/reports").mkdir(parents=True)
                (root / "docs/reports/coverage.zip").write_bytes(b"zip")
            path = f"{root / 'tools'}:{os.environ['PATH']}"
            return subprocess.run(["bash", str(root / "tools/build_docs.sh")], capture_output=True,
                                  text=True, check=False, env={**os.environ, "PATH": path})

    def test_a_checkout_needs_the_coverage_archive_and_a_source_archive_does_not(self):
        # In a worktree or a submodule, .git is a file.
        for git in ("directory", "file"):
            with self.subTest(git=git):
                checkout = self.build(git)
                self.assertNotEqual(checkout.returncode, 0, checkout.stderr)
                self.assertIn("ERROR: docs/reports/coverage.zip is missing", checkout.stderr)
                complete = self.build(git, coverage=True)
                self.assertEqual(complete.returncode, 0, complete.stderr)
                self.assertIn("Extracted docs/reports/coverage.zip", complete.stdout)
        archive = self.build()
        self.assertEqual(archive.returncode, 0, archive.stderr)
        self.assertIn("coverage.zip not present; skipping", archive.stderr)


class DocsSiteTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def source(self, name="release", version="0.8.0", extra=None):
        identity = {"version": version, "source_commit": "a" * 40, "run_id": 123, "attempt": 1}
        header = '<html><head><title>API</title></head><body><div id="top"><span id="projectnumber">&#160;' + version + '</span></div>'
        files = {"index.html": (header + '<h1 id="intro">Introduction</h1></body></html>').encode(),
                 "api/type.html": (header + '<h1 id="member">Type</h1></body></html>').encode(),
                 "search/data.js": b'const searchData = "' + name.encode() + b'";',
                 "reports/report.html": b'<html><head></head><body>Report</body></html>',
                 "docs-build.json": site.canonical({"source_commit": identity["source_commit"],
                                                    "source_run_id": 123, "source_attempt": 1})}
        files.update(extra or {})
        path = self.root / (name + ".tar")
        with tarfile.open(path, "w:") as tar:
            for key, data in files.items():
                info = tarfile.TarInfo(key)
                info.size = len(data)
                tar.addfile(info, io.BytesIO(data))
        identity["archive_sha256"] = site.bcr_source.digest(path)
        return path, identity

    def compose(self):
        sources = {"0.8.0": self.source(), "main": self.source("development", "0.9.0-pre")}
        output = self.root / "site"
        marker = site.compose(sources, "0.8.0", output)
        return output, marker

    def test_two_versions_have_isolated_search_and_stable_legacy_links(self):
        output, marker = self.compose()
        self.assertEqual(site.verify_site(output), marker)
        self.assertNotEqual((output / "main/search/data.js").read_bytes(), (output / "0.8.0/search/data.js").read_bytes())
        self.assertIn('/donner-svg/0.8.0/api/type.html', (output / "api/type.html").read_text())
        self.assertEqual(site.Page((output / "main/index.html").read_text()).versions, ["main"])
        self.assertEqual(site.Page((output / "0.8.0/index.html").read_text()).versions, ["0.8.0"])

    def test_the_root_holds_only_redirects_and_the_composition_metadata(self):
        output, _ = self.compose()
        root = {name for name in site.inventory(output) if not name.startswith(("0.8.0/", "main/"))}
        self.assertEqual(root, {"index.html", "api/type.html", "reports/report.html", "docs-site.json",
                                "_docs/versions.json", "_docs/selector.js", "_docs/selector.css"})
        for name in ("index.html", "api/type.html", "reports/report.html"):
            target = "/donner-svg/0.8.0/" + name
            with self.subTest(name=name):
                self.assertTrue((output / "0.8.0" / name).is_file())
                text = (output / name).read_text()
                self.assertLess(len(text), 1024)
                self.assertIn(f'<link rel="canonical" href="{target}" />', text)
                self.assertIn(f'location.replace("{target}" + location.search + location.hash)', text)
                self.assertIn(f'<noscript><meta http-equiv="refresh" content="0; url={target}" />', text)
                self.assertIn(f'<a href="{target}">', text)

    def test_only_pages_with_an_outline_reserve_its_space(self):
        extra = {"outline.html": b'<html><head></head><body><span id="projectnumber">0.8.0</span>'
                                 b'<div id="container"><div id="page-nav"></div></div></body></html>'}
        output = self.root / "outline-site"
        site.compose({"0.8.0": self.source(extra=extra), "main": self.source("development", extra=extra)},
                     "0.8.0", output)
        for version in ("0.8.0", "main"):
            head = (output / version / "outline.html").read_text().split("</head>")[0]
            self.assertIn("classList.add('docs-outline')", head)
            self.assertNotIn("docs-outline", (output / version / "index.html").read_text())

    def test_recovery_composition_labels_main_as_a_release_snapshot(self):
        source = self.source()
        output = self.root / "recovery-site"
        site.compose({"0.8.0": source, "main": source}, "0.8.0", output)
        self.assertEqual(site.read_json(output / "_docs/versions.json")["recovery_release"], "0.8.0")
        for name in ("0.8.0/index.html", "main/index.html", "0.8.0/api/type.html"):
            text = (output / name).read_text()
            self.assertIn("main (recovery snapshot from 0.8.0)", text)
            self.assertNotIn("main (development)", text)

    def test_absolute_report_links_stay_with_the_selected_version(self):
        text = '<a href="https://jwmcglynn.github.io/donner/reports/coverage/index.html">Coverage</a>'
        text += '<a href="/donner/0.8.0/index.html">Explicit release</a>'
        changed = site.version_links(text, "main", ["0.8.0", "main"], "/donner/")
        self.assertIn('href="/donner/main/reports/coverage/index.html"', changed)
        self.assertIn('href="/donner/0.8.0/index.html"', changed)

    def test_links_from_before_the_rename_move_to_the_current_address(self):
        namespace = 'xmlns:d="https://jwmcglynn.github.io/donner/ns/diagram/1"'
        for old in ("https://jwmcglynn.github.io/donner/", "/donner/",
                    "https://jwmcglynn.github.io/donner-svg/", "/donner-svg/"):
            text = f'<svg {namespace}></svg><a href="{old}reports/coverage/index.html">Coverage</a>'
            with self.subTest(old=old):
                changed = site.version_links(text, "0.8.0", ["0.8.0", "main"], "/donner-svg/")
                self.assertIn('href="/donner-svg/0.8.0/reports/coverage/index.html"', changed)
                self.assertIn(namespace, changed)
                named = f'<a href="{old}main/index.html">Development</a>'
                self.assertEqual(
                    site.version_links(named, "0.8.0", ["0.8.0", "main"], "/donner-svg/"),
                    '<a href="/donner-svg/main/index.html">Development</a>')
        other = '<a href="https://jwmcglynn.github.io/donner-editor/">Editor</a>'
        self.assertEqual(site.version_links(other, "main", ["main"], "/donner-svg/"), other)

    def test_hostile_filename_cannot_inject_markup_into_a_root_redirect(self):
        name = 'bad"><script>alert(1)</script>.html'
        page = b'<html><head></head><body><span id="projectnumber">0.8.0</span></body></html>'
        sources = {"0.8.0": self.source(extra={name: page}), "main": self.source("main")}
        output = self.root / "site"
        site.compose(sources, "0.8.0", output)
        text = (output / name).read_text()
        target = '/donner-svg/0.8.0/bad%22%3E%3Cscript%3Ealert%281%29%3C/script%3E.html'
        self.assertEqual(text, site.redirect_page(target))
        self.assertEqual(text.count("<script"), 1)
        self.assertEqual(text.count(target), 4)

    def test_a_root_redirect_encodes_quotes_and_ampersands(self):
        page = b'<html><head></head><body><span id="projectnumber">0.8.0</span></body></html>'
        output = self.root / "site"
        site.compose({"0.8.0": self.source(extra={"a&b's.html": page}), "main": self.source("main")},
                     "0.8.0", output)
        self.assertEqual((output / "a&b's.html").read_text(),
                         site.redirect_page("/donner-svg/0.8.0/a%26b%27s.html"))

    def test_only_main_keeps_a_coverage_report_and_releases_link_to_it(self):
        address = "https://jwmcglynn.github.io/donner-svg/reports/coverage/"
        page = ('<html><head></head><body><span id="projectnumber">%s</span>'
                f'<a class="el" href="{address}index.html">coverage\nview</a>'
                '<a href="reports/coverage/a.cc.gcov.html#L1">A</a><a href="reports/coverage.zip">ZIP</a>'
                '</body></html>')
        def extra(version):
            return {"build.html": (page % version).encode(), "reports/coverage/index.html": b"Coverage",
                    "reports/coverage/a.cc.gcov.html": b"A", "reports/coverage/gcov.css": b"css"}
        releases = {key: self.source(key, key, extra=extra(key)) for key in ("0.8.0", "0.8.1")}
        output = self.root / "site"
        marker = site.compose({**releases, "main": self.source("main", "0.9.0-pre", extra=extra("0.9.0-pre"))},
                              "0.8.1", output)
        self.assertEqual(site.verify_site(output), marker)
        report = "/donner-svg/main/reports/coverage/"
        files = [name for name in site.inventory(output) if "/coverage/" in name]
        redirects = ["0.8.0/reports/coverage/index.html", "0.8.1/reports/coverage/index.html",
                     "reports/coverage/index.html"]
        self.assertCountEqual(files, redirects + ["main/reports/coverage/" + name for name in
                                                  ("index.html", "a.cc.gcov.html", "gcov.css")])
        for name in redirects:
            self.assertEqual((output / name).read_text(), site.redirect_page(report + "index.html"))
        for version in ("0.8.0", "0.8.1"):
            text = (output / version / "build.html").read_text()
            self.assertIn(f'href="{report}index.html">coverage\nview</a> (current report of main)', text)
            self.assertIn(f'href="{report}index.html">A</a> (current report of main)', text)
            pages = site.read_json(output / version / "_docs/pages.json")["pages"]
            self.assertFalse([name for name in pages if "coverage" in name])
        for version in ("0.8.0", "0.8.1", "main"):
            self.assertIn('href="https://github.com/jwmcglynn/donner-svg/raw/' + "a" * 40
                          + '/docs/reports/coverage.zip">ZIP</a></body>', (output / version / "build.html").read_text())
        self.assertNotIn("current report of main", (output / "main/build.html").read_text())
        # The original content of a release still names every file of its signed archive.
        site.read_source(*releases["0.8.0"], self.root / "original")
        self.assertEqual(site.read_json(output / "_docs/versions.json")["original_content"]["0.8.0"],
                         site.digest(site.canonical(site.inventory(self.root / "original"))))
        with self.assertRaisesRegex(ValueError, "main has no coverage report"):
            site.compose({"0.8.0": releases["0.8.0"], "main": self.source("bare", "0.9.0-pre")},
                         "0.8.0", self.root / "bare-site")

    def test_a_release_without_a_report_links_only_to_an_existing_one(self):
        page = ('<html><head></head><body><span id="projectnumber">0.8.0</span>'
                '<a href="reports/coverage/index.html">Coverage</a></body></html>').encode()
        linking = self.source(extra={"build.html": page})
        report = {"reports/coverage/index.html": b"Coverage"}
        output = self.root / "site"
        site.compose({"0.8.0": linking, "main": self.source("main", "0.9.0-pre", extra=report)}, "0.8.0", output)
        self.assertIn('href="/donner-svg/main/reports/coverage/index.html"',
                      (output / "0.8.0/build.html").read_text())
        bare = self.source("bare", "0.9.0-pre")
        partial = self.source("partial", "0.9.0-pre", extra={"reports/coverage/gcov.css": b"css"})
        for name, main in (("bare", bare), ("partial", partial)):
            with self.subTest(main=name), self.assertRaisesRegex(ValueError, "main has no coverage report"):
                site.compose({"0.8.0": linking, "main": main}, "0.8.0", self.root / (name + "-site"))
        # The old address of a report needs one too, even if no page links to it.
        with self.assertRaisesRegex(ValueError, "main has no coverage report"):
            site.compose({"0.8.0": self.source("reporting", extra=report), "main": bare}, "0.8.0",
                         self.root / "redirect-site")
        # Without a link or a report there is nothing to check.
        site.compose({"0.8.0": self.source("unlinked"), "main": bare}, "0.8.0", self.root / "unlinked-site")

    def test_a_page_cannot_load_a_script_or_style_that_the_build_lacks(self):
        folder = self.root / "shared"
        (folder / "api").mkdir(parents=True)
        (folder / "page.js").write_text("")
        (folder / "page.css").write_text("")
        (folder / "api/type.html").write_text(
            '<script src="https://example.com/a.js"></script><script src="../page.js"></script>'
            '<link rel="stylesheet" href="../page.css"/><span id="projectnumber">0.8.0</span>')
        self.assertEqual(site.check_version(folder, "0.8.0"), 1)
        for name in ("page.js", "page.css"):
            with self.subTest(name=name):
                (folder / name).rename(folder / "elsewhere")
                with self.assertRaisesRegex(ValueError, "type.html loads a missing file: ../" + name):
                    site.check_version(folder, "0.8.0")
                (folder / "elsewhere").rename(folder / name)

    def test_a_folder_does_not_count_as_a_loaded_file(self):
        (self.root / "page.js").mkdir()
        (self.root / "index.html").write_text('<script src="page.js"></script><span id="projectnumber">0.8.0</span>')
        with self.assertRaisesRegex(ValueError, "loads a missing file: page.js"):
            site.check_version(self.root, "0.8.0")

    def test_the_page_script_loads_after_the_theme_scripts_that_it_starts(self):
        header = (Path(__file__).parent / "support/doxygen_header.html").read_text(encoding="utf-8")
        scripts = re.findall(r'<script\b[^>]*\bsrc="\$relpath\^([^"]+)"', header)
        self.assertEqual(sum(name.startswith("doxygen-awesome-") for name in scripts), 5)
        self.assertEqual(scripts[-1], "doxygen_page.js")

    def test_an_older_doxygen_may_lack_the_files_of_a_header_block_that_it_does_not_know(self):
        folder = self.root / "older"
        folder.mkdir()
        page = ('<!--BEGIN COPY_CLIPBOARD-->\n<script src="clipboard.js"></script>\n<!--END COPY_CLIPBOARD-->\n'
                '%s<span id="projectnumber">0.8.0</span>')
        (folder / "index.html").write_text(page % "")
        self.assertEqual(site.check_version(folder, "0.8.0"), 1)
        (folder / "index.html").write_text(page % '<script src="page.js"></script>')
        with self.assertRaisesRegex(ValueError, "loads a missing file: page.js"):
            site.check_version(folder, "0.8.0")

    def test_only_a_closed_header_block_excuses_a_missing_file(self):
        script = '<script src="page.js"></script>'
        number = '<span id="projectnumber">%s</span>'
        page = self.root / "index.html"
        for text in ("<!--BEGIN A-->" + script, "<!--BEGIN A-->" + script + "<!--END B-->",
                     script + "<!--END A-->", "<!--BEGIN A--><!--END A-->" + script,
                     "<!--BEGIN A--><!--BEGIN B--><!--END B-->" + script,
                     script + "<!--BEGIN A-->" + script + "<!--END A-->"):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "loads a missing file: page.js"):
                page.write_text(text + number % "0.8.0")
                site.check_version(self.root, "0.8.0")
        for text in ("<!--BEGIN A--><!--BEGIN B--><!--END B-->" + script + "<!--END A-->",
                     "<!--BEGIN A--><!--BEGIN B-->" + script + "<!--END A-->"):
            with self.subTest(text=text):
                page.write_text(text + number % "0.8.0")
                self.assertEqual(site.check_version(self.root, "0.8.0"), 1)
        page.write_text("<!--BEGIN A-->" + number % "0.8.0" + "<!--END A-->")
        self.assertEqual(site.check_version(self.root, "0.8.0"), 1)
        page.write_text("<!--BEGIN A-->" + number % "0.7.0" + "<!--END A-->")
        with self.assertRaisesRegex(ValueError, "version differs"):
            site.check_version(self.root, "0.8.0")

    def test_graph_byproducts_are_left_out_of_every_version(self):
        extra = {"a_graph.svg": b"<svg/>", "a_graph.map": b"map",
                 "api/a_graph.png": b"png", "api/a_graph.md5": b"md5"}
        output = self.root / "site"
        release = self.source(extra=extra)
        site.compose({"0.8.0": release, "main": self.source("main", "0.9.0-pre", extra=extra)}, "0.8.0", output)
        self.assertEqual([name for name in site.inventory(output) if "a_graph" in name],
                         ["0.8.0/a_graph.svg", "0.8.0/api/a_graph.png",
                          "main/a_graph.svg", "main/api/a_graph.png"])
        # The original content still names the files that were left out.
        site.read_source(*release, self.root / "original")
        self.assertEqual(site.read_json(output / "_docs/versions.json")["original_content"]["0.8.0"],
                         site.digest(site.canonical(site.inventory(self.root / "original"))))

    def test_other_map_and_checksum_files_stay(self):
        names = ["lib/app.js.map", "lib/download.md5", "lib/regions.map"]
        # An image counts only with exactly the same name.
        images = ("lib/app.svg", "lib/download_graph.png", "lib/regions_large.svg")
        extra = {name: b"data" for name in ("lib/app.js", *images, *names)}
        extra["regions.html"] = b'<html><head></head><body><a href="lib/regions.map">Map</a></body></html>'
        output = self.root / "site"
        site.compose({"0.8.0": self.source(extra=extra),
                      "main": self.source("main", "0.9.0-pre", extra=extra)}, "0.8.0", output)
        self.assertEqual([name for name in site.inventory(output) if name.endswith((".map", ".md5"))],
                         [f"{version}/{name}" for version in ("0.8.0", "main") for name in names])

    def test_page_inventory_lists_the_pages_with_a_version_selector(self):
        output = self.root / "site"
        report = {"reports/binary.html": b"<html><body>No selector</body></html>"}
        site.compose({"0.8.0": self.source(extra=report), "main": self.source("main", "0.9.0-pre")},
                     "0.8.0", output)
        pages = json.loads((output / "0.8.0/_docs/pages.json").read_bytes())["pages"]
        self.assertEqual(pages, ["api/type.html", "index.html"])
        self.assertEqual([name for name in site.inventory(output / "0.8.0") if name.startswith("_docs/")],
                         ["_docs/pages.json"])

    def test_every_source_and_view_has_an_integrity_binding(self):
        output, _ = self.compose()
        manifest = json.loads((output / "_docs/versions.json").read_bytes())
        self.assertEqual(set(manifest["original_content"]), {"0.8.0", "main"})
        self.assertEqual(manifest["versions"]["main"]["identity"]["version"], "0.9.0-pre")
        (output / "main/search/data.js").write_text("changed")
        with self.assertRaisesRegex(ValueError, "files changed"):
            site.verify_site(output)

    def test_deterministic_packing_and_archive_roundtrip(self):
        output, _ = self.compose()
        first, second = self.root / "one.tar", self.root / "two.tar"
        self.assertEqual(site.pack(output, first), site.pack(output, second))
        site.unpack(first, self.root / "restored")
        self.assertEqual(site.verify_site(self.root / "restored"), site.verify_site(output))

    def test_pages_transport_accepts_reference_root_and_directories(self):
        archive = self.root / "reference.tar"
        with tarfile.open(archive, "w:", format=tarfile.GNU_FORMAT) as tar:
            for name in ("./", "./nested/"):
                info = tarfile.TarInfo(name)
                info.type, info.mode = tarfile.DIRTYPE, 0o755
                tar.addfile(info)
            for name in ("./index.html", "./nested/" + "x" * 110 + ".html"):
                info = tarfile.TarInfo(name)
                info.mode, info.size = 0o644, 4
                tar.addfile(info, io.BytesIO(b"site"))
        site.validate_pages_archive(archive)
        site.unpack(archive, self.root / "reference-restored")
        self.assertEqual((self.root / "reference-restored/index.html").read_bytes(), b"site")

    def test_packer_uses_reference_root_directories_and_gnu_long_names(self):
        root = self.root / "input"
        (root / "nested").mkdir(parents=True)
        (root / "index.html").write_text("site")
        (root / "nested" / ("x" * 110 + ".html")).write_text("long")
        archive = self.root / "packed.tar"
        site.pack(root, archive)
        with tarfile.open(archive) as tar:
            members = tar.getmembers()
        self.assertEqual(members[0].name, ".")
        self.assertTrue(members[0].isdir())
        self.assertEqual({m.name for m in members if m.isdir()}, {".", "./nested"})
        self.assertFalse(any(m.pax_headers for m in members))
        self.assertEqual(archive.read_bytes()[257:265], b"ustar  \x00")
        self.assertIn(b"././@LongLink", archive.read_bytes())
        site.validate_pages_archive(archive)

    def test_pages_transport_rejects_regular_root_aliases(self):
        for alias in (".", "./", "./.", "././"):
            with self.subTest(alias=alias):
                archive = self.root / (str(len(alias)) + ".tar")
                with tarfile.open(archive, "w:", format=tarfile.GNU_FORMAT) as tar:
                    info = tarfile.TarInfo(alias)
                    info.mode, info.size = 0o644, 4
                    tar.addfile(info, io.BytesIO(b"site"))
                with self.assertRaises(ValueError):
                    site.validate_pages_archive(archive)

    def test_pages_transport_rejects_missing_root_or_parent_directory(self):
        for root_present in (False, True):
            with self.subTest(root_present=root_present):
                archive = self.root / (str(root_present) + ".tar")
                with tarfile.open(archive, "w:", format=tarfile.GNU_FORMAT) as tar:
                    if root_present:
                        info = tarfile.TarInfo("./")
                        info.type, info.mode = tarfile.DIRTYPE, 0o755
                        tar.addfile(info)
                    info = tarfile.TarInfo("./nested/index.html")
                    info.mode, info.size = 0o644, 4
                    tar.addfile(info, io.BytesIO(b"site"))
                with self.assertRaises(ValueError):
                    site.validate_pages_archive(archive)

    def test_pages_archive_members_use_the_required_relative_prefix(self):
        output, _ = self.compose()
        archive = self.root / "pages.tar"
        site.pack(output, archive)
        with tarfile.open(archive) as tar:
            members = tar.getmembers()
        self.assertTrue(members)
        self.assertTrue(members[0].isdir())
        self.assertEqual(members[0].name, ".")
        self.assertTrue(all(member.name.startswith("./") for member in members[1:]))
        self.assertEqual({member.name.removeprefix("./") for member in members if member.isfile()},
                         set(site.inventory(output)))

    def test_pages_transport_rejects_bare_and_mixed_names_but_legacy_restore_still_works(self):
        for names in (("index.html",), ("./index.html", "nested/page.html")):
            with self.subTest(names=names):
                archive = self.root / (str(len(names)) + ".tar")
                with tarfile.open(archive, "w:") as tar:
                    root = tarfile.TarInfo("./")
                    root.type, root.mode = tarfile.DIRTYPE, 0o755
                    tar.addfile(root)
                    for name in names:
                        member = tarfile.TarInfo(name)
                        member.mode = 0o644
                        member.size = 4
                        tar.addfile(member, io.BytesIO(b"site"))
                with self.assertRaisesRegex(ValueError, "must start with ./"):
                    site.validate_pages_archive(archive)
                site.unpack(archive, self.root / ("legacy-" + str(len(names))))

    def test_pages_transport_rejects_unsafe_members_and_unreadable_files(self):
        for kind in ("traversal", "link", "duplicate", "unreadable", "empty"):
            with self.subTest(kind=kind):
                archive = self.root / (kind + ".tar")
                with tarfile.open(archive, "w:") as tar:
                    if kind != "empty":
                        root = tarfile.TarInfo("./")
                        root.type, root.mode = tarfile.DIRTYPE, 0o755
                        tar.addfile(root)
                        info = tarfile.TarInfo("./../escape" if kind == "traversal" else "./index.html")
                        info.mode = 0o600 if kind == "unreadable" else 0o644
                        if kind == "link":
                            info.type, info.linkname = tarfile.SYMTYPE, "./target"
                        tar.addfile(info)
                        if kind == "duplicate":
                            tar.addfile(info)
                with self.assertRaises(ValueError):
                    site.validate_pages_archive(archive)

    def test_pages_transport_accepts_prefixed_long_paths(self):
        root = self.root / "long"
        root.mkdir()
        (root / ("x" * 110 + ".html")).write_text("site")
        archive = self.root / "long.tar"
        site.pack(root, archive)
        site.validate_pages_archive(archive)
        with tarfile.open(archive) as tar:
            self.assertTrue(all(not member.pax_headers for member in tar.getmembers()))
            self.assertIn("./" + "x" * 110 + ".html", tar.getnames())

    def test_archive_metadata_and_order_keep_stable_chunks_before_main(self):
        import os
        output, _ = self.compose()
        first = self.root / "first.tar"
        expected = site.pack(output, first)
        for path in output.rglob("*"):
            os.utime(path, (1000000000, 1000000000))
        self.assertEqual(site.pack(output, self.root / "second.tar"), expected)
        with tarfile.open(first) as archive:
            members = archive.getmembers()
        names = [member.name.removeprefix("./") for member in members if member.isfile()]
        main = [i for i, name in enumerate(names) if name.startswith("main/")]
        stable = [i for i, name in enumerate(names) if not name.startswith(("main/", "_docs/")) and name != "docs-site.json"]
        metadata = [i for i, name in enumerate(names) if name.startswith("_docs/") or name == "docs-site.json"]
        self.assertLess(max(stable), min(main))
        self.assertLess(max(main), min(metadata))
        self.assertTrue(all(member.mtime == 0 and member.uid == 0 and member.gid == 0
                            and member.uname == "" and member.gname == "" for member in members))

    def test_version_validation_rejects_blank_or_stale_output(self):
        for label in ("", "0.8.0-pre", "0.9.0"):
            with self.subTest(label=label):
                folder = self.root / (label or "blank")
                folder.mkdir()
                (folder / "index.html").write_text('<span id="projectnumber">' + label + '</span>')
                with self.assertRaisesRegex(ValueError, "version differs"):
                    site.check_version(folder, "0.8.0")

    def test_source_archive_build_does_not_inherit_a_parent_git_identity(self):
        output = self.root / "html"
        output.mkdir()
        (output / "index.html").write_text('<span id="projectnumber">0.8.0</span>')
        with mock.patch.object(site.bcr_source, "git") as git:
            self.assertEqual(site.write_version_record(output, "0.8.0", self.root), 1)
        git.assert_not_called()
        self.assertEqual(site.read_json(output / "docs-version.json"),
                         {"schema": 1, "semantic_version": "0.8.0", "source_commit": None})

    def test_a_source_commit_is_a_full_hash(self):
        archive, identity = self.source()
        for commit in ("", "a" * 39, "a" * 41, "A" * 40, "g" * 40, "a" * 40 + "\n", "main", 'a"' * 20):
            with self.subTest(commit=commit), self.assertRaisesRegex(ValueError, "invalid source identity"):
                site.read_source(archive, {**identity, "source_commit": commit}, self.root / "wrong")

    def test_source_identity_and_optional_version_record_are_bound(self):
        archive, identity = self.source(extra={"docs-version.json": site.canonical({"schema": 1,
            "semantic_version": "0.8.0-pre", "source_commit": "a" * 40})})
        with self.assertRaisesRegex(ValueError, "recorded docs version differs"):
            site.read_source(archive, identity, self.root / "wrong")

    def test_legacy_marker_is_accepted_but_wrong_source_is_rejected(self):
        archive, identity = self.source()
        identity["source_commit"] = "b" * 40
        with self.assertRaisesRegex(ValueError, "marker does not match"):
            site.read_source(archive, identity, self.root / "wrong")

    def test_missing_stable_main_and_mislabeled_release_are_rejected(self):
        archive, identity = self.source()
        for sources in ({"0.8.0": (archive, identity)}, {"main": (archive, identity)},
                        {"0.8.0": (archive, {**identity, "version": "0.9.0"}), "main": (archive, identity)}):
            with self.subTest(keys=list(sources)), self.assertRaises(ValueError):
                site.compose(sources, "0.8.0", self.root / "bad")
            if (self.root / "bad").exists():
                import shutil
                shutil.rmtree(self.root / "bad")

    def test_archive_rejects_traversal_links_and_duplicate_files(self):
        for kind in ("traversal", "link", "duplicate"):
            path = self.root / (kind + ".tar")
            with tarfile.open(path, "w:") as tar:
                member = tarfile.TarInfo("../escape" if kind == "traversal" else "index.html")
                if kind == "link":
                    member.type = tarfile.SYMTYPE
                    member.linkname = str(self.root / "link-target")
                tar.addfile(member)
                if kind == "duplicate":
                    tar.addfile(member)
            with self.subTest(kind=kind), self.assertRaisesRegex(ValueError, "unsafe|duplicate"):
                site.unpack(path, self.root / kind)

    def test_reserved_routes_and_output_reuse_are_rejected(self):
        archive, identity = self.source(extra={"main/index.html": b"nested"})
        with self.assertRaisesRegex(ValueError, "composition paths"):
            site.read_source(archive, identity, self.root / "nested")
        with self.assertRaisesRegex(ValueError, "already exist"):
            site.empty(self.root)

    def test_file_and_total_size_limits_are_enforced(self):
        archive, _ = self.source()
        with mock.patch.object(site, "MAX_FILE", 2), self.assertRaisesRegex(ValueError, "size limit"):
            site.unpack(archive, self.root / "limited")

    def test_an_oversized_site_is_refused_with_the_size_of_every_version(self):
        output, _ = self.compose()
        archive = self.root / "fits.tar"
        site.pack(output, archive)
        size = archive.stat().st_size
        parts = (r"0\.8\.0: [\d,]+ bytes, \d+ files and directories; "
                 r"main: [\d,]+ bytes, \d+ files and directories; "
                 r"root: [\d,]+ bytes, \d+ files and directories$")
        with mock.patch.object(site, "MAX_SITE", size - 1), self.assertRaisesRegex(
                ValueError, f"{size:,} bytes of at most {size - 1:,} and .*; " + parts):
            site.pack(output, self.root / "oversized.tar")
        sources = {"0.8.0": self.source(), "main": self.source("development", "0.9.0-pre")}
        content = sum(path.stat().st_size for path in output.rglob("*") if path.is_file())
        # Composition checks the size before it writes docs-site.json.
        members = sum(1 for _ in output.rglob("*")) - 1
        for limit, value in (("MAX_SITE", content), ("MAX_FILES", members)):
            with self.subTest(limit=limit), mock.patch.object(site, limit, value), \
                 self.assertRaisesRegex(ValueError, "too large to publish: .*; " + parts):
                site.compose(sources, "0.8.0", self.root / ("over-" + limit))

    def test_packing_reports_the_space_left_and_how_many_releases_fit(self):
        root = self.root / "sized"
        for name, size in (("0.8.0", 5000), ("0.10.0", 1024), ("main", 512)):
            (root / name).mkdir(parents=True)
            (root / name / "index.html").write_bytes(b"x" * size)
        # The newest release takes two headers and two blocks of 512 bytes, as two members.
        def report(**limits):
            with mock.patch.multiple(site, **limits), \
                 contextlib.redirect_stdout(io.StringIO()) as output:
                site.pack(root, self.root / f"sized-{len(list(self.root.iterdir()))}.tar")
            return output.getvalue()
        archive = self.root / "reference.tar"
        with contextlib.redirect_stdout(io.StringIO()):
            site.pack(root, archive)
        size = archive.stat().st_size
        text = report(MAX_SITE=size + 3 * 2048 + 2047, MAX_FILES=100)
        self.assertIn("0.10.0: 2,048 bytes, 2 files and directories", text)
        self.assertIn("Space left: 8,191 bytes and 93 files and directories,"
                      " room for 3 more releases as large as 0.10.0 or main without its coverage report,"
                      " whichever is larger\n", text)
        # The site has 6 members and must stay below the limit, so 9 leaves 2 and 11 leaves 4.
        for limit, room in ((7, 0), (8, 0), (9, 1), (10, 1), (11, 2)):
            with self.subTest(limit=limit):
                text = report(MAX_SITE=size + 10 * 2048, MAX_FILES=limit)
                self.assertIn(f"{limit - 7} files and directories, room for {room} more releases", text)
        with self.assertRaisesRegex(ValueError, "6 files and directories of fewer than 6"):
            report(MAX_SITE=size + 10 * 2048, MAX_FILES=6)
        self.assertIn("room for 0 more releases", report(MAX_SITE=size, MAX_FILES=100))
        # Main counts without its coverage report, once it is larger than the newest release.
        (root / "main/reports/coverage").mkdir(parents=True)
        (root / "main/reports/coverage/index.html").write_bytes(b"x" * 50_000)
        (root / "main/index.html").write_bytes(b"x" * 2560)
        larger = self.root / "larger.tar"
        with contextlib.redirect_stdout(io.StringIO()):
            site.pack(root, larger)
        size = larger.stat().st_size
        # Without the report, main has two directories and a file: 3 headers and 5 blocks.
        self.assertIn("room for 2 more releases", report(MAX_SITE=size + 3 * 4096 - 1, MAX_FILES=100))
        self.assertIn("room for 3 more releases", report(MAX_SITE=size + 3 * 4096, MAX_FILES=100))
        # The site has 9 members, and main 3 without its report and 5 with it.
        self.assertIn("room for 2 more releases", report(MAX_SITE=size + 10 * 4096, MAX_FILES=16))

    def test_navigation_inputs_cannot_escape_the_site(self):
        for path in ("../x", "/x", "a//b", "a/./b", "%2e%2e/x", "x?next=y", "x\\y", "x#y"):
            with self.subTest(path=path), self.assertRaises(ValueError):
                site.safe_path(path)
        self.assertEqual(site.safe_path("api/type.html"), "api/type.html")


if __name__ == "__main__":
    unittest.main()
