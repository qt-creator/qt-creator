#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

import tempfile
import unittest
from pathlib import Path

from build_qt_tools import (ABILITY_STOPPED_RETURNS, INSTALLED_RUN_KEY_MARKER,
                            INSTALLED_RUN_RECORD, INSTALLED_RUN_SCHEME_PREFIX,
                            INSTALLED_RUN_UID_MARKER, TEMPLATE_ABI, TEMPLATE_APP_SOURCES,
                            add_installed_run_support,
                            check_guarded_ability, check_installed_run_markers,
                            require_dropped_before_logging)

ABILITY_PATH = Path("QAbility.ets")


def ability_fixture(without: str = "", duplicate: str = "") -> str:
    methods = {
        "onCreate": "(want: Want, launchParam: AbilityConstant.LaunchParam) {\n"
                    "    hilog.info(0, 'tag', 'create %{public}s', JSON.stringify(want));\n"
                    "    QAbilityStage.initQtAppContextIfNeeded("
                    "this.context.getApplicationContext());\n"
                    "    qpa.handleAbility('create');\n  }\n",
        "onNewWant": "(want: Want, launchParam: AbilityConstant.LaunchParam): void {\n"
                     "    qpa.handleAbility('new');\n  }\n",
    }
    for name in ABILITY_STOPPED_RETURNS:
        methods.setdefault(name, "() {\n    qpa.handleAbility('" + name + "');\n  }\n")
    lines = ["export default class QAbility extends UIAbility {"]
    for name, rest in methods.items():
        if name == without:
            continue
        lines.append("  " + name + rest)
        if name == duplicate:
            lines.append("  " + name + rest)
    lines.append("}")
    return "\n".join(lines) + "\n"


STAGE_FIXTURE = (
    "export default class QAbilityStage extends AbilityStage {\n"
    "  onNewProcessRequest(want: Want): string {\n"
    "    hilog.info(0, 'tag', 'request %{public}s', JSON.stringify(want));\n"
    "    return 'a';\n  }\n"
    "  onAcceptWant(want: Want): string {\n"
    "    hilog.info(0, 'tag', 'accept %{public}s', JSON.stringify(want));\n"
    "    return 'b';\n  }\n"
    "}\n")


QT = Path("/qt/harmonyos_arm64_v8a")

BUILD_PROFILE_FIXTURE = (
    '{\n  "buildOption": {\n    "externalNativeOptions": {\n'
    '      "abiFilters": [\n        "x86_64",\n        "arm64-v8a"\n      ]\n'
    '    }\n  }\n}\n')


def make_project(root: Path, ability: str) -> Path:
    main = root / "entry/src/main"
    for directory in ("cpp/types/libentry", "ets/qability", "ets/qabilitystage"):
        (main / directory).mkdir(parents=True, exist_ok=True)
    (main / "cpp/hello.cpp").write_text("")
    (main / "cpp/CMakeLists.txt").write_text("add_library(entry SHARED hello.cpp)\n")
    (main / "ets/qability/QAbility.ets").write_text(ability)
    (main / "ets/qabilitystage/QAbilityStage.ets").write_text(STAGE_FIXTURE)
    (root / "entry/build-profile.json5").write_text(BUILD_PROFILE_FIXTURE)
    return root


class TemplatePatchingTest(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    def patched_ability(self) -> str:
        project = make_project(self.root, ability_fixture())
        add_installed_run_support(project, QT)
        return (project / "entry/src/main/ets/qability/QAbility.ets").read_text()

    def test_native_module_links_the_qt_core_of_its_abi_only(self) -> None:
        project = make_project(self.root, ability_fixture())
        add_installed_run_support(project, QT)
        cmake = (project / "entry/src/main/cpp/CMakeLists.txt").read_text()
        self.assertIn('target_link_libraries(entry PRIVATE "{}/lib/libQt6Core.so")'.format(
            QT.as_posix()), cmake)
        profile = (project / "entry/build-profile.json5").read_text()
        self.assertIn('"abiFilters": ["{}"]'.format(TEMPLATE_ABI), profile)
        self.assertNotIn("x86_64", profile)

    def test_every_lifecycle_method_returns_early_after_a_failed_launch(self) -> None:
        source = self.patched_ability()
        for name in ABILITY_STOPPED_RETURNS:
            body = source.split("  " + name + "(", 1)[1].split("\n  }\n", 1)[0]
            self.assertEqual(body.count("this.qtcLaunchFailed"), 1, name)

    def patched_stage(self) -> str:
        project = make_project(self.root, ability_fixture())
        add_installed_run_support(project, QT)
        return (project / "entry/src/main/ets/qabilitystage/QAbilityStage.ets").read_text()

    def test_qt_parameters_are_dropped_only_for_the_run_scheme(self) -> None:
        guard = "if (!want.uri?.toLowerCase().startsWith('{}')) {{\n      return;".format(
            INSTALLED_RUN_SCHEME_PREFIX)
        for source in (self.patched_ability(), self.patched_stage()):
            declaration = source.split("qtcDropQtParameters(want: Want): void {", 1)[1]
            self.assertTrue(declaration.lstrip().startswith(guard))

    def test_launch_and_drop_use_the_same_scheme(self) -> None:
        source = self.patched_ability()
        self.assertEqual(
            source.count("startsWith('{}')".format(INSTALLED_RUN_SCHEME_PREFIX)), 2)

    def test_helper_accepts_the_same_scheme(self) -> None:
        helper = (TEMPLATE_APP_SOURCES / "qtcoutput_launch.cpp").read_text()
        self.assertIn('schemePrefix = "{}";'.format(INSTALLED_RUN_SCHEME_PREFIX), helper)

    def test_missing_lifecycle_method_is_refused(self) -> None:
        project = make_project(self.root, ability_fixture(without="onBackground"))
        with self.assertRaisesRegex(SystemExit, "onBackground method"):
            add_installed_run_support(project, QT)

    def test_duplicated_lifecycle_method_is_refused(self) -> None:
        project = make_project(self.root, ability_fixture(duplicate="onForeground"))
        with self.assertRaisesRegex(SystemExit, "onForeground method"):
            add_installed_run_support(project, QT)

    def test_unguarded_call_into_qt_is_refused(self) -> None:
        source = self.patched_ability()
        check_guarded_ability(source, ABILITY_PATH)
        for modifier in ("", "private ", "async ", "static "):
            unguarded = source.rstrip("\n").removesuffix("}") + (
                "\n  " + modifier + "extra() {\n    qpa.handleAbility('extra');\n  }\n}\n")
            with self.assertRaisesRegex(SystemExit, "calls Qt without checking", msg=modifier):
                check_guarded_ability(unguarded, ABILITY_PATH)

    def test_ability_that_never_drops_the_parameters_is_refused(self) -> None:
        source = self.patched_ability()
        self.assertIn("    this.qtcDropQtParameters(want);\n", source)
        undropped = source.replace("    this.qtcDropQtParameters(want);\n", "")
        with self.assertRaisesRegex(SystemExit, "does not drop Qt's parameters"):
            check_guarded_ability(undropped, ABILITY_PATH)

    def test_ability_that_logs_before_the_drop_is_refused(self) -> None:
        source = self.patched_ability()
        drop = "    this.qtcDropQtParameters(want);\n"
        logged = source.replace(drop, "    hilog.info(0, 'tag', 'early');\n" + drop)
        with self.assertRaisesRegex(SystemExit, "logs the parameters before dropping"):
            check_guarded_ability(logged, ABILITY_PATH)

    def test_logging_before_the_drop_is_refused(self) -> None:
        method = ("(want: Want) {\n    hilog.info(0, 'tag', 'x');\n"
                  "    this.qtcDropQtParameters(want);\n")
        with self.assertRaisesRegex(SystemExit, "logs the parameters before dropping"):
            require_dropped_before_logging(method, "onNewWant", ABILITY_PATH)
        with self.assertRaisesRegex(SystemExit, "does not drop Qt's parameters"):
            require_dropped_before_logging("(want: Want) {\n    return;\n", "onNewWant",
                                           ABILITY_PATH)
        require_dropped_before_logging(
            "(want: Want) {\n    this.qtcDropQtParameters(want);\n"
            "    hilog.info(0, 'tag', 'x');\n", "onNewWant", ABILITY_PATH)

    def test_stage_drops_parameters_before_logging(self) -> None:
        project = make_project(self.root, ability_fixture())
        add_installed_run_support(project, QT)
        stage = (project / "entry/src/main/ets/qabilitystage/QAbilityStage.ets").read_text()
        for name in ("onNewProcessRequest", "onAcceptWant"):
            method = stage.split("  " + name + "(", 1)[1].split("\n  }\n", 1)[0]
            require_dropped_before_logging(method, name, ABILITY_PATH)

    def test_installed_run_markers_must_occur_exactly_once(self) -> None:
        record = self.root / INSTALLED_RUN_RECORD
        record.parent.mkdir(parents=True)
        markers = INSTALLED_RUN_KEY_MARKER + " " + INSTALLED_RUN_UID_MARKER
        record.write_text(markers)
        check_installed_run_markers(self.root)
        for contents in (INSTALLED_RUN_KEY_MARKER, markers + " " + INSTALLED_RUN_UID_MARKER):
            record.write_text(contents)
            with self.assertRaisesRegex(SystemExit, "Expected exactly one"):
                check_installed_run_markers(self.root)


if __name__ == "__main__":
    unittest.main()
