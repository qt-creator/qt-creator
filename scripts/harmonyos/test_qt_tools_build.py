#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

import subprocess
import tempfile
import unittest
from pathlib import Path

from build_qt_tools import match_zlib_names, private_api_arguments

DEVELOPER_BUILD = ["-DFEATURE_developer_build=ON", "-DWARNINGS_ARE_ERRORS=OFF"]


def write_config(qt: Path, text: str) -> Path:
    config = qt / "include" / "QtCore" / "qconfig.h"
    config.parent.mkdir(parents=True)
    config.write_text(text)
    return config


class PrivateApiArgumentsTest(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.qt = Path(self.directory.name)

    def tearDown(self) -> None:
        self.directory.cleanup()

    def test_developer_build_is_matched(self) -> None:
        write_config(self.qt, "#define QT_FEATURE_gui 1\n#define QT_BUILD_INTERNAL\n")
        self.assertEqual(private_api_arguments(self.qt), DEVELOPER_BUILD)

    def test_release_build_adds_nothing(self) -> None:
        write_config(self.qt, "#define QT_FEATURE_gui 1\n")
        self.assertEqual(private_api_arguments(self.qt), [])

    def test_forwarding_header_of_a_build_tree_is_followed(self) -> None:
        source = self.qt / "src" / "qconfig.h"
        source.parent.mkdir()
        source.write_text("#define QT_FEATURE_gui 1\n#define QT_BUILD_INTERNAL\n")
        write_config(self.qt, '#include "{}" // IWYU pragma: export\n'.format(source))
        self.assertEqual(private_api_arguments(self.qt), DEVELOPER_BUILD)

    def test_header_without_features_is_refused(self) -> None:
        write_config(self.qt, "#pragma once\n")
        with self.assertRaises(SystemExit):
            private_api_arguments(self.qt)


class MatchZlibNamesTest(unittest.TestCase):
    ZCONF = "#ifndef ZCONF_H\n#define Z_PREFIX\n#endif\n"

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        root = Path(self.directory.name)
        self.source = root / "qtbase"
        self.zconf = self.source / "src" / "3rdparty" / "zlib" / "src" / "zconf.h"
        self.zconf.parent.mkdir(parents=True)
        self.zconf.write_text(self.ZCONF)
        git = ["git", "-C", str(self.source), "-c", "user.name=test",
               "-c", "user.email=test@example.com"]
        subprocess.run(git + ["init", "-q"], check=True)
        subprocess.run(git + ["add", "."], check=True)
        subprocess.run(git + ["commit", "-q", "-m", "zlib"], check=True)
        self.qt = root / "qt"
        (self.qt / "lib").mkdir(parents=True)

    def tearDown(self) -> None:
        self.directory.cleanup()

    def match(self, symbol: bytes) -> str:
        (self.qt / "lib" / "libQt6Core.so").write_bytes(b"\0" + symbol + b"\0")
        match_zlib_names(self.source, self.qt)
        return self.zconf.read_text()

    def test_prefixed_names_keep_the_prefix(self) -> None:
        self.assertEqual(self.match(b"z_inflateInit2_"), self.ZCONF)

    def test_names_of_the_system_zlib_drop_the_prefix(self) -> None:
        self.assertNotIn("Z_PREFIX", self.match(b"inflateInit2_"))

    def test_prefix_is_restored_for_a_prefixed_qt(self) -> None:
        self.match(b"inflateInit2_")
        self.assertEqual(self.match(b"z_inflateInit2_"), self.ZCONF)


if __name__ == "__main__":
    unittest.main()
