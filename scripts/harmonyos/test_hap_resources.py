#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

import tempfile
import unittest
from pathlib import Path

from build_hap import DESKTOP_RUNNER_SOURCES, copy_resources


class CopyResourcesTest(unittest.TestCase):
    def test_runner_sources_stay_out_of_the_device_package(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            share = Path(directory) / "share"
            (share / "harmonyos").mkdir(parents=True)
            (share / "templates").mkdir()
            for name in DESKTOP_RUNNER_SOURCES + ("qtchost.cpp", "qtcload.cpp"):
                (share / "harmonyos" / name).write_text(name)
            (share / "templates" / "qtcrunner.cpp").write_text("unrelated")
            resources = Path(directory) / "resources"
            resources.mkdir()
            (resources / "stale").write_text("stale")

            copy_resources(share, resources)

            self.assertEqual(sorted(path.name for path in (resources / "harmonyos").iterdir()),
                             ["qtchost.cpp", "qtcload.cpp"])
            self.assertTrue((resources / "templates" / "qtcrunner.cpp").exists())
            self.assertFalse((resources / "stale").exists())


if __name__ == "__main__":
    unittest.main()
