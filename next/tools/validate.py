"""Bounded native product acceptance; never connects to a real device."""

import subprocess
import sys
import argparse
import tempfile
from pathlib import Path

from build import ROOT, build_test_targets, run
from resource_generation import _identity, retire_output
from tool_environment import checked_directory


def validate(selected, playwright=None):
    parent = checked_directory(ROOT, ".local/tmp")
    scratch = Path(tempfile.mkdtemp(prefix="wvd-test-", dir=parent))
    owner = _identity(scratch)
    try:
        if playwright is not None:
            if not playwright or any(arg.split("=")[0] in {
                    "--output", "--config", "-c", "--reporter", "--last-failed", "--last-failed-file",
                    "--trace-dir", "--update-snapshots", "-u"} for arg in playwright):
                raise RuntimeError("PLAYWRIGHT_SCOPED_ARGUMENTS_REQUIRED")
            run("playwright", ["node", "node_modules/@playwright/test/cli.js", "test", *playwright],
                cwd=ROOT / "web", scratch=scratch)
        else:
            validate_cases(selected, scratch)
    finally:
        retire_output(scratch, owner)


def validate_cases(selected, scratch):
    native = scratch / "build/native/Release"
    from package_functional import release_paths
    live, pending = release_paths()
    product = pending if pending.exists() or not live else live
    if not (product / "pack/manifest.json").is_file():
        raise RuntimeError("原生候选缺少封存资源，请先运行 tools/build.py")
    cases = [
        ("native-flow", [native / "test_native_flow.exe"]),
        ("native-devices", [native / "test_native_devices.exe"]),
        ("native-capture", [native / "test_native_capture.exe",
                            native / "capture_stall_helper.exe"]),
        ("native-author", [native / "test_native_author.exe"]),
        ("native-coordinator", [native / "test_native_coordinator.exe"]),
        ("native-application", [native / "test_native_application.exe",
                                product / "pack", product / "data/quest.json"]),
        ("native-recognition", [native / "test_native_recognition.exe",
                                  product / "pack/image/Inn.png"]),
        ("native-ocr", [native / "test_native_ocr.exe",
                          product / "pack/model/ocr"]),
    ]
    cases = [(name, command) for name, command in cases if selected == "all" or name in selected]
    chosen = {Path(command[0]).stem for _, command in cases}
    if "test_native_capture" in chosen:
        chosen.add("capture_stall_helper")
    build_test_targets(scratch, sorted(chosen))
    for name, command in cases:
        run(name, [str(item) for item in command], scratch=scratch)
    print("Native offline product acceptance finished; real device and game NOT_RUN.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Explicitly scoped native offline validation; no game actions.")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--all", action="store_true", help="Run the complete existing offline acceptance suite")
    group.add_argument("--case", action="append", choices=["native-" + name for name in
        ("flow", "devices", "capture", "author", "coordinator", "application", "recognition", "ocr")])
    group.add_argument("--playwright", nargs=argparse.REMAINDER,
                       help="Run scoped Playwright checks in disposable output, e.g. --playwright --list")
    options = parser.parse_args()
    if not options.all and not options.case and options.playwright is None:
        parser.print_help()
        sys.exit(0)
    try:
        validate("all" if options.all else options.case, options.playwright)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print(str(error), file=sys.stderr)
        sys.exit(1)
