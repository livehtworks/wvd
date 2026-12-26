"""Build the single native WVD Next product and its Vue workbench."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import base64
import argparse
import time
from dependency_tree import manifest_digest, tree_identity
import tempfile
import package_functional
from tool_environment import tool_environment

ROOT = Path(__file__).resolve().parents[1]


def cmake_path():
    if tool := shutil.which("cmake"):
        return tool
    installer = Path(os.environ.get("ProgramFiles(x86)", "")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not installer.is_file():
        raise RuntimeError("找不到 VS 2022 CMake 组件")
    installs = json.loads(subprocess.check_output([
        str(installer), "-products", "*", "-version", "[17.0,18.0)",
        "-format", "json", "-utf8",
    ]).decode("utf-8-sig"))
    for install in installs:
        path = Path(install["installationPath"]) / "Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"
        if path.is_file():
            return str(path)
    raise RuntimeError("已安装的 VS 2022 中没有 CMake 组件")


def run(name, command, cwd=ROOT, timeout_seconds=1200, *, scratch=None):
    from resource_generation import _identity, retire_output
    from tool_environment import checked_directory
    environment = tool_environment(ROOT)
    if scratch is None:
        environment.pop("WVD_CLOSURE_ROOT", None)
        folder = Path(tempfile.mkdtemp(prefix="wvd-build-", dir=checked_directory(ROOT, ".local/logs")))
    else:
        scratch = Path(scratch)
        if scratch.parent != ROOT / ".local/tmp" or not scratch.is_dir():
            raise RuntimeError("TEST_OUTPUT_OUTSIDE_SCRATCH")
        folder = checked_directory(ROOT, scratch.relative_to(ROOT) / "logs")
        environment["WVD_CLOSURE_ROOT"] = str(scratch)
    owner = _identity(folder)
    log = folder / (name + ".log")
    temp = folder / "tmp"
    temp.mkdir(exist_ok=True)
    _identity(temp)
    environment.update(TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp))
    try:
        _run_logged(name, command, cwd, timeout_seconds, log, environment)
    except BaseException as exc:
        if scratch is None:
            try:
                retire_output(folder, owner)
            except Exception as cleanup:
                raise RuntimeError(f"{exc}; command cleanup failed: {cleanup}") from exc
        raise
    if scratch is None:
        retire_output(folder, owner)
        return None
    return log


def _run_logged(name, command, cwd, timeout_seconds, log, environment):
    started = time.monotonic()
    print(name, flush=True)
    pwsh = shutil.which("pwsh")
    if not pwsh:
        raise RuntimeError("Bounded build ownership requires PowerShell 7")
    executable, *arguments = [str(item) for item in command]
    resolved = shutil.which(executable)
    if not resolved:
        raise RuntimeError("BUILD_EXECUTABLE_NOT_FOUND:" + executable)
    executable = str(Path(resolved).absolute())
    if executable.lower().endswith((".cmd", ".bat")):
        arguments = ["/d", "/s", "/c", subprocess.list2cmdline([executable, *arguments])]
        executable = os.environ.get("COMSPEC", "C:/Windows/System32/cmd.exe")
    payload = base64.b64encode(json.dumps([executable, arguments], ensure_ascii=False).encode("utf-8")).decode("ascii")
    literal = lambda text: "'" + str(text).replace("'", "''") + "'"
    script = "$ErrorActionPreference='Stop'; Import-Module " + literal(ROOT / "tools/memory_trace_support.psm1") + "; "
    script += "$command=[Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('" + payload + "'))|ConvertFrom-Json; "
    script += "Invoke-TraceTool -Executable $command[0] -Arguments $command[1] -RecordOnly -Log " + literal(log)
    script += " -ScratchTemp " + literal(environment["TEMP"])
    script += " -TimeoutSeconds " + str(int(timeout_seconds)) + " -OutputLimit 67108864"
    encoded = base64.b64encode(script.encode("utf-16-le")).decode("ascii")
    result = subprocess.run([pwsh, "-NoProfile", "-EncodedCommand", encoded], cwd=cwd,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout_seconds + 15,
                            env=environment)
    if result.returncode:
        print(result.stdout.decode("utf-8", errors="replace")[-2000:])
        if log.exists():
            with log.open("rb") as output:
                output.seek(max(0, log.stat().st_size - 4000))
                print(output.read().decode("utf-8", errors="replace"))
        raise RuntimeError(f"{name} 失败 (exit={result.returncode})，日志名: {log.name}")
    print(f"  OK {time.monotonic()-started:.1f}s", flush=True)


def build_test_targets(scratch, targets):
    """Configure a fresh test-only tree; never link into the release tree."""
    cmake = cmake_path()
    tree = scratch / "build"
    run("contract-configure", [cmake, "--preset", "windows-x64", "-B", tree], scratch=scratch)
    run("contract-build", [cmake, "--build", tree, "--config", "Release", "--target", *targets],
        scratch=scratch)


def install_web(npm):
    web = ROOT / "web"
    modules = web / "node_modules"
    stamp = ROOT / ".local/web-install.sha256"
    inputs = {name: package_functional.sha256(web / name) for name in ("package.json", "package-lock.json")}
    inputs["toolchain"] = package_functional.sha256(ROOT / "dependencies.lock.json")

    def installed_digest():
        return manifest_digest({"inputs": inputs, "modules": tree_identity(modules)})

    if modules.is_dir() and stamp.is_file() and stamp.read_text(encoding="ascii").strip() == installed_digest():
        print("npm: installed files match lock and toolchain", flush=True)
        return
    run("npm-ci", [npm, "ci", "--prefer-offline", "--ignore-scripts", "--no-fund", "--no-audit"], web)
    stamp.write_text(installed_digest(), encoding="ascii")


def build():
    npm = shutil.which("npm.cmd")
    if npm is None:
        raise RuntimeError("找不到 npm")
    lock = json.loads((ROOT / "dependencies.lock.json").read_text(encoding="utf-8"))
    for name, executable in (("node", shutil.which("node")), ("npm", npm)):
        if not executable:
            raise RuntimeError("找不到 " + name)
        version = subprocess.check_output([executable, "--version"], text=True,
                                          env=tool_environment(ROOT)).strip().removeprefix("v")
        if version != lock["toolchain"][name]:
            raise RuntimeError(f"{name} 需要 {lock['toolchain'][name]}，实际 {version}")
    cmake = cmake_path()
    # Warm builds verify actual installed bytes at the build boundary. Only
    # missing installations need the network-capable preparation commands.
    from tool_environment import PATHS
    headers = ROOT / PATHS["WVD_NEXT_CACHE"]
    native = ROOT / ".local/native-deps"
    if not all((headers / name).exists() for name in ("boost_1_90_0", "boost-1.90.0.tar.gz", "json-3.11.3.hpp")) or not (
            ROOT / ".local/dependencies.json").is_file():
        run("dependencies", [sys.executable, str(ROOT / "tools/dependencies.py")])
    binaries = json.loads((ROOT / "native-dependencies.lock.json").read_text(encoding="utf-8"))["binaries"]
    if (not all((native / name).is_dir() for name in ("opencv-unpacked", "ort-unpacked")) or
        any(not (native / "archives" / item["filename"]).is_file() for item in binaries) or
        any(not (ROOT / file["source"]).is_file() for model in package_functional.OCR_MODELS.values()
            for file in model["files"].values())):
        run("native-dependencies", [sys.executable, str(ROOT / "tools/prepare_native.py")])
    package_functional.sync_authoring_resources()
    package_functional.require_committed_inputs()
    install_web(npm)
    run("native-configure", [cmake, "--preset", "windows-x64"])
    package_functional.begin_build()
    run("web-build", [npm, "run", "build"], ROOT / "web")
    run("native-build", [cmake, "--build", "--preset", "windows-release", "--target", "automationd"])
    package_functional.finish_build()
    started = time.monotonic()
    print("candidate:", package_functional.package(), flush=True)
    print(f"package {time.monotonic()-started:.1f}s", flush=True)
    print("Maa-free Windows candidate ready; legacy wvd.exe/config/mod untouched.")


def build_heap_analyzer():
    project = ROOT / "tools/heap_analyzer/HeapAnalyzer.csproj"
    run("heap-restore", ["dotnet", "restore", project, "--locked-mode",
                         "--source", "https://api.nuget.org/v3/index.json"])
    run("heap-build", ["dotnet", "build", project, "-c", "Release", "--no-restore"])


if __name__ == "__main__":
    try:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--heap-analyzer", action="store_true", help="Build only the offline heap analysis tool")
        args = parser.parse_args()
        build_heap_analyzer() if args.heap_analyzer else build()
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print(str(error), file=sys.stderr)
        sys.exit(1)
