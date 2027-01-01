"""Exercise the license job with in-memory mutations, without modifying the checkout."""
import json
import unittest

from tools import check_licenses as policy


class LicenseChecks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.original = policy.tracked(policy.ROOT)
        cls.catalog = json.loads(cls.original[policy.POLICY])

    def setUp(self):
        self.files = self.original.copy()

    def reject(self, pattern):
        with self.assertRaisesRegex(ValueError, pattern):
            policy.verify(self.files)

    def test_bundle_contains_full_notices_and_wiiuse_exception(self):
        result = policy.verify(self.files)
        for record in self.catalog["notices"].values():
            with self.subTest(component=record["path"]):
                self.assertIn(policy.notice(self.files, record["path"]).decode(), result)
                self.assertIn(record["source"], result)
        self.assertIn("18. Exceptions", result)
        self.assertIn("independent modules", result)
        self.assertIn("This is an altered version", result)
        self.assertIn("Jean-Philip Desjardins", result)

    def test_edited_notices_fail_individually(self):
        for record in self.catalog["notices"].values():
            with self.subTest(component=record["path"]):
                self.files = self.original.copy()
                name = record["path"]
                if name == policy.PUFF:
                    self.files[name] = self.files[name].replace(b"Copyright", b"Removed", 1)
                else:
                    self.files[name] += b"Modified"
                self.reject("modified notice")

    def test_missing_and_unregistered_notices(self):
        del self.files[self.catalog["notices"]["wiiuse"]["path"]]
        self.reject("Missing notice")
        self.files = self.original.copy()
        self.files["pkg/LICENSE.txt"] = b"New terms"
        self.reject("additional license")

    def test_removed_credit(self):
        self.files[policy.CREDITS] = self.files[policy.CREDITS].replace(b"Mark Adler", b"Someone")
        self.reject("author credits")

    def test_wrong_revision(self):
        name = policy.VENDOR + "/README.md"
        self.files[name] = self.files[name].replace(policy.PIN.encode(), b"main")
        self.reject("revision")

    def test_unreviewed_import_or_source_change(self):
        for name in ("third_party/library/file.cpp", policy.VENDOR + "/runtime/src/gs/gs.cpp"):
            with self.subTest(name=name):
                self.files = self.original.copy()
                self.files[name] = b"// Unreviewed"
                self.reject("third_party")

    def test_unreviewed_source_terms(self):
        self.files["tools/new.hpp"] = b"/* SPDX-License-Identifier: GPL-3.0-or-later */"
        self.reject("source license")

    def test_dependency_drift(self):
        for path, data in (("tools/requirements-mcp.txt", b"mcp==2.0"),
                           ("pkg/requirements.txt", b"demo==1"),
                           ("pkg/CMakeLists.txt", b"FetchContent_Declare(lib)"),
                           ("wii-runner/Makefile", b"WII_LIBS := -lother"),
                           (".github/workflows/demo.yml", b"- uses: actions/checkout@main")):
            with self.subTest(path=path):
                self.files = self.original.copy()
                self.files[path] = data
                self.reject("Review")

    def test_extra_link_flag(self):
        self.files["wii-runner/Makefile"] += b"\nEXTRA_LIBS := -ldemo\n"
        self.reject("Wii library")

    def test_private_files_and_unreviewed_artwork(self):
        for path in ("game.iso", "firmware.BIN", "out/BOOT.DOL", "system.cnf", "SCUS_000.00",
                     "assets/other.png", "private.txt", policy.LOGO):
            with self.subTest(path=path):
                self.files = self.original.copy()
                self.files[path] = b"abc\0" if path == "private.txt" else b"dummy"
                self.reject("Remove private|Changed logo")

    def test_no_relabeling_of_the_vendored_license(self):
        catalog = json.loads(self.files[policy.POLICY])
        catalog["notices"]["recompiler"]["license"] = "GPL-3.0-only"
        self.files[policy.POLICY] = json.dumps(catalog).encode()
        self.reject("MIT license")
