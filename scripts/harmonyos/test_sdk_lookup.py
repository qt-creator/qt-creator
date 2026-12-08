#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

import tempfile
import unittest
from pathlib import Path

from build_hap import clang_version, lldb_server


def make_sdk(root: Path, versions: list[str]) -> Path:
    for version in versions:
        server = (root / "native/llvm/lib/clang" / version / "bin/aarch64-linux-ohos"
                  / "lldb-server")
        server.parent.mkdir(parents=True)
        server.write_text(version)
    return root


class SdkLookupTest(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    def test_newest_version_is_taken_by_number(self) -> None:
        make_sdk(self.root, ["9.0.0", "15.0.4", "10.0.0"])
        self.assertEqual(clang_version(self.root / "native"), "15.0.4")

    def test_asked_version_wins_over_newer(self) -> None:
        make_sdk(self.root, ["15.0.4", "10.0.0"])
        self.assertEqual(clang_version(self.root / "native", "10.0.0"), "10.0.0")
        self.assertEqual(lldb_server(self.root, "10.0.0").read_text(), "10.0.0")

    def test_missing_asked_version_names_what_there_is(self) -> None:
        make_sdk(self.root, ["15.0.4"])
        with self.assertRaisesRegex(SystemExit, "No clang 12.0.0.*15.0.4"):
            clang_version(self.root / "native", "12.0.0")

    def test_no_version_is_an_error(self) -> None:
        (self.root / "native/llvm/lib/clang").mkdir(parents=True)
        with self.assertRaisesRegex(SystemExit, "No clang version directory"):
            clang_version(self.root / "native")

    def test_server_comes_from_the_given_directory_only(self) -> None:
        make_sdk(self.root / "one", ["15.0.4"])
        make_sdk(self.root / "two", ["16.0.0"])
        self.assertEqual(lldb_server(self.root / "one").read_text(), "15.0.4")
        self.assertEqual(lldb_server(self.root / "two").read_text(), "16.0.0")

    def test_version_without_a_server_is_an_error(self) -> None:
        make_sdk(self.root, ["15.0.4"])
        (self.root / "native/llvm/lib/clang/16.0.0").mkdir()
        with self.assertRaisesRegex(SystemExit, "No lldb-server"):
            lldb_server(self.root)


if __name__ == "__main__":
    unittest.main()
