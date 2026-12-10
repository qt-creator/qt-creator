#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

import tempfile
import unittest
from pathlib import Path

from build_qt_tools import private_api_arguments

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


if __name__ == "__main__":
    unittest.main()
