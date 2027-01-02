"""Tests for build_defs/check_gpu_wait_limits.py on the checked-in tree and synthetic inputs."""

import os
from pathlib import Path
import textwrap
import unittest

from build_defs import check_gpu_wait_limits as check

_TREE_FILES = (
    "build_defs/BUILD.bazel",
    "build_defs/rules.bzl",
    "donner/editor/editor_product_config.bzl",
    "donner/editor/tests/BUILD.bazel",
    "donner/gpu/shader/BUILD.bazel",
    "donner/gpu/vulkan/tests/vulkan_driver_test.bzl",
    "donner/script/BUILD.bazel",
    "donner/svg/renderer/geode/BUILD.bazel",
    "donner/svg/renderer/geode/benchmarks/BUILD.bazel",
    "donner/svg/renderer/tests/BUILD.bazel",
    "examples/BUILD.bazel",
)


def _repo_root():
    if "TEST_SRCDIR" in os.environ and "TEST_WORKSPACE" in os.environ:
        return Path(os.environ["TEST_SRCDIR"]) / os.environ["TEST_WORKSPACE"]
    return Path(__file__).resolve().parent.parent


class GpuWaitLimitPolicyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = _repo_root()
        cls.tree = {path: (root / path).read_text(encoding="utf-8") for path in _TREE_FILES}

    def test_checked_in_macros_and_build_files_pass(self):
        self.assertEqual([], check.problems(self.tree))

    def test_macro_taking_opens_gpu_device_must_add_or_forward_limit(self):
        bad_cc_macro = textwrap.dedent("""            def custom_gpu_test(name, deps = [], opens_gpu_device = False):
                cc_test(name = name, deps = deps)
        """)
        found = check.problems({"donner/example/macros.bzl": bad_cc_macro})
        self.assertEqual(1, len(found), found)
        self.assertIn("//donner/example:macros.bzl:custom_gpu_test", found[0])
        self.assertIn("test_gpu_wait_limit", found[0])

        bad_delegate = textwrap.dedent("""            def custom_editor_test(name, deps = [], opens_gpu_device = False):
                donner_cc_test(name = name + "_impl", deps = deps)
        """)
        found = check.problems({"donner/example/macros.bzl": bad_delegate})
        self.assertEqual(1, len(found), found)
        self.assertIn("//donner/example:macros.bzl:custom_editor_test", found[0])
        self.assertIn("does not forward", found[0])

        good_cc_macro = textwrap.dedent("""            def custom_gpu_test(name, deps = [], opens_gpu_device = False, product_gpu_wait_limits = None):
                neutral = variant_neutral_test_lib(name = name, deps = deps)
                test_deps = deps
                if opens_gpu_device and not product_gpu_wait_limits:
                    test_deps = test_deps + [Label("//donner/svg/renderer/geode:test_gpu_wait_limit")]
                cc_test(name = name, deps = test_deps)
        """)
        self.assertEqual([], check.problems({"donner/example/macros.bzl": good_cc_macro}))

    def test_text_that_names_the_limit_does_not_add_it(self):
        label = "//donner/svg/renderer/geode:test_gpu_wait_limit"
        docstring_only = textwrap.dedent("""\
            def custom_gpu_test(name, deps = [], opens_gpu_device = False, product_gpu_wait_limits = None):
                \'\'\'Adds %s.\'\'\'
                cc_test(name = name, deps = deps)
        """) % label
        fail_only = textwrap.dedent("""\
            def custom_editor_test(name, deps = [], opens_gpu_device = False):
                if not deps:
                    fail("needs %s")
                donner_cc_test(name = name + "_impl", deps = deps)
        """) % label
        for macro, source in (("custom_gpu_test", docstring_only), ("custom_editor_test", fail_only)):
            with self.subTest(macro=macro):
                found = check.problems({"donner/example/macros.bzl": source})
                self.assertEqual(1, len(found), found)
                self.assertIn("//donner/example:macros.bzl:" + macro, found[0])

        documented = textwrap.dedent("""\
            def custom_gpu_test(name, deps = [], opens_gpu_device = False, product_gpu_wait_limits = None):
                \'\'\'Adds %s.\'\'\'
                neutral = variant_neutral_test_lib(name = name, deps = deps)
                cc_test(name = name, deps = deps + [Label("%s")])
        """) % (label, label)
        self.assertEqual([], check.problems({"donner/example/macros.bzl": documented}))

    def test_multi_transitioned_gpu_test_requires_dep_with_opens_gpu_device(self):
        bad_build = textwrap.dedent("""            donner_cc_test(
                name = "foo_tests_impl",
                srcs = ["Foo_tests.cc"],
            )
            donner_multi_transitioned_test(
                name = "foo_tests",
                dep = ":foo_tests_impl",
                opens_gpu_device = True,
                renderer_backend = "geode",
            )
        """)
        found = check.problems({"donner/example/BUILD.bazel": bad_build})
        self.assertEqual(1, len(found), found)
        self.assertIn("//donner/example:foo_tests", found[0])
        self.assertIn("//donner/example:foo_tests_impl", found[0])

        good_build = bad_build.replace(
            'srcs = ["Foo_tests.cc"],',
            'srcs = ["Foo_tests.cc"],\n    opens_gpu_device = True,',
        )
        self.assertEqual([], check.problems({"donner/example/BUILD.bazel": good_build}))

    def test_product_gpu_wait_limits_requires_written_reason(self):
        for bad_value in ("True", '""', '"   "'):
            with self.subTest(value=bad_value):
                bad_build = textwrap.dedent("""                    donner_cc_test(
                        name = "limit_tests",
                        opens_gpu_device = True,
                        product_gpu_wait_limits = %s,
                    )
                """ % bad_value)
                found = check.problems({"donner/example/BUILD.bazel": bad_build})
                self.assertEqual(1, len(found), found)
                self.assertIn("//donner/example:limit_tests", found[0])
                self.assertIn("written reason", found[0])

        good_build = textwrap.dedent("""            donner_cc_test(
                name = "limit_tests",
                opens_gpu_device = True,
                product_gpu_wait_limits = "Checks GeodeDevice default wait limits against product constants.",
            )
        """)
        self.assertEqual([], check.problems({"donner/example/BUILD.bazel": good_build}))

    def test_written_reason_may_name_the_limit(self):
        build = textwrap.dedent("""\
            donner_cc_test(
                name = "limit_tests",
                opens_gpu_device = True,
                product_gpu_wait_limits = "Checks the product limit, without test_gpu_wait_limit.",
            )
        """)
        self.assertEqual([], check.problems({"donner/example/BUILD.bazel": build}))

    def test_manual_test_gpu_wait_limit_in_build_file_is_rejected(self):
        bad_build = textwrap.dedent("""            donner_cc_test(
                name = "manual_limit_tests",
                opens_gpu_device = True,
                deps = [
                    "//donner/svg/renderer/geode:test_gpu_wait_limit",
                ],
            )
        """)
        found = check.problems({"donner/example/BUILD.bazel": bad_build})
        self.assertEqual(1, len(found), found)
        self.assertIn("//donner/example:manual_limit_tests", found[0])
        self.assertIn("test_gpu_wait_limit", found[0])

        definition = textwrap.dedent("""            donner_cc_library(
                name = "test_gpu_wait_limit",
                testonly = 1,
                alwayslink = True,
            )
        """)
        self.assertEqual([], check.problems({check.WAIT_LIMIT_BUILD: definition}))


if __name__ == "__main__":
    unittest.main()
