#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
TEMPLATE_APP = HERE / "template-app"


class TemplateNativeTest(unittest.TestCase):
    def test_launch_parsing(self):
        compiler = shutil.which("c++")
        if not compiler:
            self.skipTest("no host C++ compiler named c++")
        with tempfile.TemporaryDirectory() as directory:
            program = Path(directory) / "test_qtcoutput_launch"
            subprocess.run([compiler, "-std=c++20", "-Wall", "-Werror",
                            "-I", str(TEMPLATE_APP), "-I", str(HERE / "test-stubs"),
                            str(HERE / "test_qtcoutput_launch.cpp"),
                            str(TEMPLATE_APP / "qtcoutput_launch.cpp"),
                            str(TEMPLATE_APP / "qtcoutput_log.cpp"),
                            "-o", str(program)], check=True)
            result = subprocess.run([str(program)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
