#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

"""Build Qt Creator for a HarmonyOS device, with all it needs there, as a package.

Everything runs in the image that docker/Dockerfile describes, which holds
host tools only and is built locally. The inputs are mounted read-only:

- the installer's Qt for HarmonyOS, with the desktop Qt of the same version
  beside it,
- the HarmonyOS command-line tools, of the API level of the device-hosted
  SDK (26 for the pinned one), unpacked or as the zip they are downloaded as,
  which is unpacked into --path once,
- optionally the device-hosted SDK, for the toolchain that lets the device
  build and package: the command-line tools for HarmonyOS hosts as a tarball
  or unpacked. Without it, the toolchain stage downloads a pinned version,
- optionally the signing profile, certificate and keystore, and a file with
  the passphrase of the keystore, and the profile and certificate for the
  runner, whose bundle name is a different one. The runner uses the same
  keystore unless it is given one of its own,
- this checkout, as the Qt Creator sources and the scripts.

The image is for x86-64, because so are the command-line tools for Linux, and
Docker emulates it on other hosts. For the same reason, Qt has to come from a
Linux installation and the command-line tools have to be the ones for Linux,
also on macOS and Windows.

The work trees of the stages have paths that differ only in case. A --path on
a file system that ignores case, as macOS and Windows have by default, keeps
only the packages, and everything else lives in a Docker volume.

The stages, each a script beside this one, and what they leave in --path:

    packages    install_third_party.py      packages/arm64-ohos
    tools       build_qt_tools.py           tools
    creator     build_creator.py            creator
    toolchain   build_device_toolchain.py   toolchain
    hap         build_hap.py                qtcreator.hap, or qtcreator-unsigned.hap
    runner      build_runner_hap.py         qtcrunner.hap, or qtcrunner-unsigned.hap

All other sources are pinned downloads. A later run reuses what the earlier
one left in --path, so after the first run a stage costs little unless its
inputs changed.

The packages are installed with "hdc install -r <path>/qtcreator.hap" and
"hdc install -r <path>/qtcrunner.hap". Qt Creator on the device runs what it
builds through the runner.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shlex
import subprocess
import sys
import zipfile
from pathlib import Path

import build_device_toolchain
import build_hap
import build_qt_tools
import build_runner_hap

IMAGE = "qtc-harmonyos"
HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[1]
STAGES = ["packages", "tools", "creator", "toolchain", "hap", "runner"]
PLATFORM = "linux/amd64"


def absolute(path: str) -> Path:
    return Path(path).expanduser().resolve()


def run(command: list) -> None:
    command = [str(part) for part in command]
    print("+ {}".format(" ".join(command)), flush=True)
    if subprocess.run(command).returncode != 0:
        raise SystemExit("{} failed".format(" ".join(command[:2])))


def device_api_level(args, stages: list[str]) -> int | None:
    if "toolchain" in stages:
        return build_device_toolchain.device_sdk_api_level(args.device_sdk)
    toolchain = args.path / "toolchain"
    if (toolchain / "oh-uni-package.json").is_file():
        return build_device_toolchain.native_api_level(toolchain)
    return None


def is_linux_x64(head: bytes) -> bool:
    """Whether head is the start of an ELF file for x86-64."""
    return head[:4] == b"\x7fELF" and head[18:20] == b"\x3e\x00"


def head_of(path: Path) -> bytes:
    with path.open("rb") as file:
        return file.read(20)


def check_linux_qt(qt: Path) -> None:
    qmake = qt.parent / "gcc_64" / "bin" / "qmake"
    if not qmake.is_file() or not is_linux_x64(head_of(qmake)):
        raise SystemExit("No desktop Qt for Linux at {}. Everything builds in a Linux "
                         "container, so Qt has to come from a Linux installation, also on "
                         "other hosts".format(qmake.parents[1]))


def check_linux_sdk(sdk: Path) -> None:
    """Refuse command-line tools for another host than Linux on x86-64."""
    tool = "openharmony/native/llvm/bin/llvm-nm"
    head = b""
    if sdk.is_dir():
        candidates = [sdk / "sdk/default" / tool, sdk / "default" / tool, sdk / tool,
                      sdk / tool.split("/", 1)[1]]
        found = [candidate for candidate in candidates if candidate.is_file()]
        if found:
            head = head_of(found[0])
            # Unpacked on a file system that ignores case, the sysroot lost headers.
            netfilter = found[0].parents[2] / "sysroot/usr/include/linux/netfilter"
            if not (netfilter / "xt_mark.h").is_file() or not (netfilter / "xt_MARK.h").is_file():
                raise SystemExit("The sysroot in {} lacks headers that differ only in case "
                                 "from others. Pass the zip instead".format(sdk))
    elif zipfile.is_zipfile(sdk):
        with zipfile.ZipFile(sdk) as archive:
            names = [name for name in archive.namelist() if name.endswith("/" + tool)]
            if names:
                with archive.open(names[0]) as member:
                    head = member.read(20)
    if not is_linux_x64(head):
        raise SystemExit("{} are not the command-line tools for Linux on x86-64. Everything "
                         "builds in a Linux container, so it needs those, also on other "
                         "hosts".format(sdk))


def is_case_sensitive(directory: Path) -> bool:
    probe = directory / ".Case-Probe"
    probe.touch()
    try:
        return not (directory / ".case-probe").exists()
    finally:
        probe.unlink()


def mount(kind: str, source, target: str, read_only: bool = False) -> list[str]:
    """--mount rather than -v, which splits a Windows path at the colon of the drive."""
    def field(text: str) -> str:
        # The fields are CSV.
        if "," in text or '"' in text:
            return '"{}"'.format(text.replace('"', '""'))
        return text

    fields = ["type=" + kind, field("source={}".format(source)), field("target=" + target)]
    return ["--mount", ",".join(fields + (["readonly"] if read_only else []))]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qt", type=absolute, required=True,
                        help="the installer's Qt for HarmonyOS, such as "
                             "~/Qt/6.12.1/harmonyos_arm64_v8a, with the desktop Qt beside it")
    parser.add_argument("--sdk", type=absolute, required=True,
                        help="HarmonyOS command-line tools, the directory or the zip they "
                             "are downloaded as, of the device-hosted SDK's API level")
    parser.add_argument("--device-sdk", type=absolute,
                        help="the device-hosted SDK, the tarball of the command-line "
                             "tools for HarmonyOS hosts or the directory it was unpacked "
                             "into. Downloaded by default")
    parser.add_argument("--path", type=absolute, required=True,
                        help="directory for everything the stages produce and their work "
                             "trees")
    parser.add_argument("--source", type=absolute, default=SOURCE,
                        help="Qt Creator sources, this checkout by default")
    parser.add_argument("--stages", default=",".join(STAGES),
                        help="comma-separated stages to run, all by default")
    parser.add_argument("--profile", type=absolute, help="signing profile, .p7b")
    parser.add_argument("--certificate", type=absolute, help="signing certificate, .cer")
    parser.add_argument("--keystore", type=absolute, help="keystore with the key, .p12")
    parser.add_argument("--key-alias", help="alias of the key in the keystore")
    parser.add_argument("--keystore-password-file", type=absolute,
                        help="file holding the passphrase of the keystore and the key")
    parser.add_argument("--bundle", help="bundle name, the one the signing profile is for")
    parser.add_argument("--runner-profile", type=absolute,
                        help="signing profile for the runner, .p7b")
    parser.add_argument("--runner-certificate", type=absolute,
                        help="signing certificate for the runner, .cer")
    parser.add_argument("--runner-keystore", type=absolute,
                        help="keystore with the key for the runner, .p12. The one of "
                             "--keystore by default")
    parser.add_argument("--runner-key-alias",
                        help="alias of the key for the runner. The one of --key-alias by "
                             "default")
    parser.add_argument("--runner-keystore-password-file", type=absolute,
                        help="file holding the passphrase of the runner's keystore and key. "
                             "The one of --keystore-password-file by default")
    parser.add_argument("--runner-bundle",
                        help="bundle name of the runner, the one its profile is for")
    parser.add_argument("--mcp-port", type=build_hap.port,
                        help="start the MCP server on this port. For development packages")
    parser.add_argument("--mcp-token-file", type=absolute,
                        help="file with the token the MCP server requires. Without it, "
                             "the token beside the package is used, or a new one is "
                             "written there")
    parser.add_argument("--work-volume",
                        help="Docker volume for the work trees, with only the packages put "
                             "into --path. One named after --path if that ignores case, none "
                             "otherwise")
    parser.add_argument("--docker", default="docker", help="docker executable")
    args = parser.parse_args()

    stages = args.stages.split(",")
    unknown = set(stages) - set(STAGES)
    if unknown:
        raise SystemExit("Unknown stages: {}".format(", ".join(sorted(unknown))))
    if not (args.qt.parent / "sha1s.txt").is_file():
        raise SystemExit("No sha1s.txt beside {}".format(args.qt))
    check_linux_qt(args.qt)
    if not args.sdk.exists():
        raise SystemExit("No command-line tools at {}".format(args.sdk))
    check_linux_sdk(args.sdk)
    # Before the hours the stages ahead of the tools take.
    if "tools" in stages:
        build_qt_tools.check_version(args.qt)
    if {"tools", "toolchain"} & set(stages):
        device_api = device_api_level(args, stages)
        if device_api is not None:
            build_device_toolchain.check_api_levels(
                int(build_hap.sdk_package(args.sdk)["apiVersion"]), device_api)
    # A wrong profile would otherwise only show when the last stages sign.
    if args.profile and "hap" in stages:
        build_hap.check_profile(args.profile, args.bundle or build_hap.BUNDLE,
                                with_mcp_options=build_hap.has_mcp_options(args))
    if args.runner_profile and "runner" in stages:
        build_hap.check_profile(args.runner_profile,
                                args.runner_bundle or build_runner_hap.BUNDLE,
                                with_mcp_options=False)
    args.path.mkdir(parents=True, exist_ok=True)
    volume = args.work_volume
    if not volume and not is_case_sensitive(args.path):
        volume = "qtc-harmonyos-" + hashlib.sha256(str(args.path).encode()).hexdigest()[:12]

    mounts = {"/scripts": HERE, "/qt": args.qt.parent, "/source": args.source}
    qt = "/qt/" + args.qt.name
    unpack = ""
    if args.sdk.is_dir():
        sdk = "/sdk"
        mounts[sdk] = args.sdk
    elif args.sdk.is_file():
        sdk = "/out/command-line-tools"
        archive = "/inputs/sdk/" + args.sdk.name
        mounts[archive] = args.sdk
        # unzip keeps the permission bits, which zipfile drops.
        unpack = ("test -d {sdk} || {{ rm -rf {tmp} && unzip -q {archive} -d {tmp} && "
                  "mv {tmp}/command-line-tools {sdk} && rm -rf {tmp}; }} && ").format(
                      sdk=sdk, tmp="/out/sdk-unpacking", archive=shlex.quote(archive))
    else:
        raise SystemExit("No command-line tools at {}".format(args.sdk))
    commands = {
        "packages": ["/scripts/install_third_party.py", "--sdk", sdk,
                     "--path", "/out/packages"],
        "tools": ["/scripts/build_qt_tools.py", "--qt", qt, "--sdk", sdk,
                  "--packages", "/out/packages/arm64-ohos", "--path", "/out/tools"],
        "creator": ["/scripts/build_creator.py", "--qt", qt, "--sdk", sdk,
                    "--source", "/source", "--packages", "/out/packages/arm64-ohos",
                    "--path", "/out/creator"],
        "toolchain": ["/scripts/build_device_toolchain.py", "--sdk", sdk,
                      "--path", "/out/toolchain"],
        "hap": ["/scripts/build_hap.py", "--build", "/out/creator", "--qt", qt,
                "--sdk", sdk, "--packages", "/out/packages/arm64-ohos",
                "--source", "/source"],
        "runner": ["/scripts/build_runner_hap.py", "--qt", qt, "--sdk", sdk,
                   "--packages", "/out/packages/arm64-ohos", "--source", "/source",
                   "--path", "/out/runner"],
    }

    if args.device_sdk:
        mounts["/device-sdk"] = args.device_sdk if args.device_sdk.is_dir() \
            else args.device_sdk.parent
        commands["toolchain"] += ["--device-sdk", "/device-sdk" if args.device_sdk.is_dir()
                                  else "/device-sdk/" + args.device_sdk.name]

    # Each file on its own, so that nothing else beside it becomes visible, and under
    # its own name, because the signing tool goes by the extension.
    for option, value in [("--profile", args.profile), ("--certificate", args.certificate),
                          ("--keystore", args.keystore),
                          ("--keystore-password-file", args.keystore_password_file),
                          ("--mcp-token-file", args.mcp_token_file)]:
        if value is not None:
            inside = "/inputs/{}/{}".format(option.lstrip("-"), value.name)
            mounts[inside] = value
            commands["hap"] += [option, inside]
    # The runner has a profile of its own, and uses Qt Creator's key unless it is given one.
    runner_signing = [("--profile", args.runner_profile),
                      ("--certificate", args.runner_certificate)]
    if args.runner_profile:
        runner_signing += [("--keystore", args.runner_keystore or args.keystore),
                           ("--keystore-password-file", args.runner_keystore_password_file
                            or args.keystore_password_file)]
    for option, value in runner_signing:
        if value:
            inside = "/inputs/runner-{}/{}".format(option.lstrip("-"), value.name)
            mounts[inside] = value
            commands["runner"] += [option, inside]
    if args.key_alias:
        commands["hap"] += ["--key-alias", args.key_alias]
    if args.runner_profile and (args.runner_key_alias or args.key_alias):
        commands["runner"] += ["--key-alias", args.runner_key_alias or args.key_alias]
    if args.runner_bundle:
        commands["runner"] += ["--bundle", args.runner_bundle]
    if args.bundle:
        commands["hap"] += ["--bundle", args.bundle]
    if args.mcp_port is not None:
        commands["hap"] += ["--mcp-port", str(args.mcp_port)]
    outputs = {"hap": "/out/qtcreator.hap" if args.keystore else "/out/qtcreator-unsigned.hap",
               "runner": "/out/qtcrunner.hap" if args.runner_profile
               else "/out/qtcrunner-unsigned.hap"}
    for stage, output in outputs.items():
        commands[stage] += ["--output", output]

    run([args.docker, "build", "--platform", PLATFORM, "-t", IMAGE, HERE / "docker"])

    # Through the interpreter, since a checkout on Windows has no executable bits.
    lines = []
    for stage in [stage for stage in STAGES if stage in stages]:
        line = shlex.join(["python3"] + commands[stage])
        # A toolchain from an earlier run, which may be inside the volume.
        if stage == "hap" and "--toolchain" not in commands["hap"]:
            line += " $(test -d /out/toolchain/bin && echo --toolchain /out/toolchain)"
        lines.append(line)
    script = unpack + " && ".join(lines)

    # Windows has no user IDs, and Docker Desktop maps the files of the mounts itself.
    user = ["--user", "{}:{}".format(os.getuid(), os.getgid())] if hasattr(os, "getuid") \
        else []
    command = [args.docker, "run", "--rm", "--platform", PLATFORM, "-e", "HOME=/out"]
    if volume:
        run([args.docker, "volume", "create", volume])
        if user:
            run([args.docker, "run", "--rm", "--platform", PLATFORM]
                + mount("volume", volume, "/out")
                + [IMAGE, "chown", user[1], "/out"])
        command += mount("volume", volume, "/out") + mount("bind", args.path, "/results")
        results = [output for stage, output in outputs.items() if stage in stages]
        if "hap" in stages:
            results.append(Path(outputs["hap"]).with_suffix(".mcp-token").as_posix())
        if results:
            script += " && for file in {}; do test ! -e $file || cp $file /results/; " \
                      "done".format(" ".join(results))
    else:
        command += mount("bind", args.path, "/out")
    for inside, outside in mounts.items():
        command += mount("bind", outside, inside, read_only=True)
    run(command + user + [IMAGE, "sh", "-c", script])
    if volume:
        print("The work trees are in the Docker volume {}".format(volume))
    return 0


if __name__ == "__main__":
    sys.exit(main())
