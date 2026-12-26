"""Stage an independent Maa-free Windows candidate without touching existing installs."""

import hashlib
import json
from datetime import datetime, timezone
import os
from pathlib import Path
import shutil
import subprocess
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "dist/wvd-next-native"
OCR_MODELS = json.loads((ROOT / "resources/recognition/ocr-models.json").read_text(encoding="utf-8"))["models"]


def _generate_authoring_resources(pack, *, check_only=False):
    """同步两份作者JSON及语义配方实际引用的扩展素材，不扫描日志或用户mod。"""
    manifest_path = pack / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    members = {row["path"]: row for row in manifest["files"]}
    changed = False
    for name in ("semantic-assets.json", "public-flows.json"):
        source = ROOT / "resources/authoring" / name
        target = pack / "parameters" / name
        relative = "parameters/" + name
        if relative not in members or target.is_symlink() or not target.is_file():
            raise RuntimeError("作者资源包成员不安全或缺失: " + relative)
        content = source.read_bytes()
        json.loads(content.decode("utf-8"))
        digest = hashlib.sha256(content).hexdigest()
        if target.read_bytes() != content:
            if check_only:
                return True
            target.write_bytes(content)
            changed = True
        row = members[relative]
        if row["sha256"] != digest or row.get("bytes") != len(content):
            row["sha256"] = digest
            row["bytes"] = len(content)
            changed = True
    catalogue = json.loads((ROOT / "resources/authoring/semantic-assets.json").read_text(encoding="utf-8"))

    def image_references(value):
        if isinstance(value, dict):
            if value.get("mode") == "template" and isinstance(value.get("image"), str):
                yield value["image"]
            for child in value.values():
                yield from image_references(child)
        elif isinstance(value, list):
            for child in value:
                yield from image_references(child)

    for image in sorted(set(image_references(catalogue["resources"]))):
        name = Path(image + ".png")
        if name.is_absolute() or ".." in name.parts or "\\" in image or ":" in image:
            raise RuntimeError("作者素材路径非法: " + image)
        source = ROOT / "resources/images" / name
        if not source.is_file():
            continue  # 旧素材来自既有清单，不借此扫描/替换其权威来源。
        target = pack / "image" / name
        if source.is_symlink() or target.is_symlink():
            raise RuntimeError("作者素材链接不安全: " + image)
        content = source.read_bytes()
        relative = "image/" + name.as_posix()
        digest = hashlib.sha256(content).hexdigest()
        if not target.is_file() or target.read_bytes() != content:
            if check_only:
                return True
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(content)
            changed = True
        row = members.get(relative)
        if row is None:
            row = {"path": relative, "source": "next/resources/images/" + name.as_posix()}
            manifest["files"].append(row)
            members[relative] = row
        if row.get("sha256") != digest or row.get("bytes") != len(content):
            row["sha256"] = digest
            row["bytes"] = len(content)
            changed = True
    if check_only:
        return changed
    if changed:
        manifest["files"].sort(key=lambda row: row["path"])
        identity = {"files": manifest["files"], "aliases": manifest.get("aliases", {})}
        manifest["revision"] = hashlib.sha256(json.dumps(identity, sort_keys=True,
            ensure_ascii=False, separators=(",", ":")).encode("utf-8")).hexdigest()
        temporary = manifest_path.with_suffix(".json.tmp")
        temporary.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        os.replace(temporary, manifest_path)


def sync_authoring_resources():
    """Explicit source-generation transaction; staging a candidate never calls it."""
    from resource_generation import generate_transaction
    def seed_missing(pack):
        manifest = json.loads((pack / "manifest.json").read_text(encoding="utf-8"))
        for row in manifest["files"]:
            target = pack / row["path"]
            if target.exists():
                continue
            source = (ROOT.parent / row["source"]).resolve()
            if not source.is_relative_to(ROOT.parent) or source.is_symlink() or not source.is_file():
                raise RuntimeError("RESOURCE_SOURCE_MISSING:" + row["path"])
            if sha256(source) != row["sha256"] or source.stat().st_size != row["bytes"]:
                raise RuntimeError("RESOURCE_SOURCE_CHANGED:" + row["path"])
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
    from resource_generation import _inventory
    extra = _inventory([ROOT / "resources/images", ROOT / "resources/authoring"])
    generate_transaction(ROOT / "packs/wvd", _generate_authoring_resources,
                         needs_update=lambda path: _generate_authoring_resources(path, check_only=True),
                         seed_missing=seed_missing, additional_bytes=extra["logical_bytes"],
                         additional_entries=extra["entry_count"])


def source_identity():
    repo = ROOT.parent
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=repo, text=True, timeout=20).strip()
    # Hash consumed working-tree bytes; a documentation-only commit is provenance,
    # not a new product binary identity. The index is never a build input.
    names = subprocess.check_output(["git", "ls-files", "--cached", "--others", "--exclude-standard", "-z",
        "--", "next", "docs"], cwd=repo, timeout=20).split(b"\0")
    product, documentation = hashlib.sha256(), hashlib.sha256()
    count = 0
    for raw in sorted(set(item for item in names if item)):
        name = raw.decode("utf-8", errors="surrogateescape")
        file = repo / name
        if file.is_symlink():
            raise RuntimeError("BUILD_SOURCE_SYMLINK_REJECTED:" + name)
        if not file.is_file():
            continue
        doc = name.startswith(("docs/", "next/docs/")) or file.name in ("README.md", "AGENTS.md")
        digest = documentation if doc else product
        digest.update(raw + b"\0" + sha256(file).encode("ascii") + b"\0")
        if not doc:
            count += 1
    return {"source_commit": head, "product_inputs_sha256": product.hexdigest(),
            "product_input_count": count, "documentation_sha256": documentation.hexdigest()}


def same_product_inputs(frozen):
    current = source_identity()
    return frozen.get("product_inputs_sha256") == current["product_inputs_sha256"] and \
        frozen.get("product_input_count") == current["product_input_count"]


def check_authoring_assets():
    model_lock = ROOT / "resources/recognition/ocr-models.json"
    compiled_models = ROOT / "build/generated/ocr_models.sha256"
    if not compiled_models.is_file() or compiled_models.read_text(encoding="ascii").strip() != sha256(model_lock):
        raise RuntimeError("OCR模型锁与编译产物不一致，请重新配置构建")
    source = ROOT / "resources/authoring/semantic-assets.json"
    packed = ROOT / "packs/wvd/parameters/semantic-assets.json"
    compiled_hash = ROOT / "build/generated/semantic_catalogue.sha256"
    if not compiled_hash.is_file() or compiled_hash.read_text(encoding="ascii").strip() != sha256(source):
        raise RuntimeError("语义源已变化但原生探针未重新配置构建")
    if source.read_bytes() != packed.read_bytes():
        raise RuntimeError("繁中语义目录与运行资源包不一致，请先同步 semantic-assets.json")
    if (ROOT / "resources/authoring/public-flows.json").read_bytes() != \
            (ROOT / "packs/wvd/parameters/public-flows.json").read_bytes():
        raise RuntimeError("作者流程与运行资源包不一致，请先同步 public-flows.json")
    catalogue = json.loads(source.read_text(encoding="utf-8"))
    referenced = set()

    def collect(value):
        if isinstance(value, dict):
            if value.get("mode") == "template" and isinstance(value.get("image"), str):
                referenced.add(value["image"])
            for child in value.values():
                collect(child)
        elif isinstance(value, list):
            for child in value:
                collect(child)

    collect(catalogue["resources"])
    missing = {path.stem for path in (ROOT / "resources/images").glob("*_zh_hant.png")} - referenced
    if missing:
        raise RuntimeError("繁中素材尚未接入语义目录: " + ", ".join(sorted(missing)))


def sha256(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def checked_copy(source, target, expected=None):
    if not source.is_file():
        raise RuntimeError("缺少打包输入: " + str(source))
    if expected and sha256(source) != expected:
        raise RuntimeError("打包输入哈希不符: " + str(source))
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)
    if sha256(target) != sha256(source):
        raise RuntimeError("打包复制校验失败: " + str(target))


BUILD_RECEIPT = ROOT / ".local/build-input.json"


def require_committed_inputs():
    changed = subprocess.check_output(["git", "status", "--porcelain=v1", "-z", "--untracked-files=all",
        "--", "next", ":(exclude)next/docs", ":(exclude)next/**/README.md", ":(exclude)next/**/AGENTS.md"],
        cwd=ROOT.parent, timeout=20)
    if changed:
        raise RuntimeError("COMMIT_PRODUCT_INPUTS_BEFORE_PACKAGING:" +
                           changed.split(b"\0", 1)[0].decode("utf-8", errors="replace"))


def begin_build():
    """资源同步和 CMake 配置结束后冻结输入；不把打包时的 HEAD 当作构建来源。"""
    require_committed_inputs()
    check_authoring_assets()
    from verify_build_dependencies import verify
    receipt = {"schema": 2, "state": "BUILDING", "source": source_identity(),
               "consumed_dependencies": verify(),
               "started_at_utc": datetime.now(timezone.utc).isoformat()}
    BUILD_RECEIPT.parent.mkdir(parents=True, exist_ok=True)
    BUILD_RECEIPT.write_text(json.dumps(receipt, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return receipt


def build_artifacts():
    paths = [ROOT / "build/Release" / name for name in
             ("automationd.exe", "wvd-capture-host.exe", "opencv_world4120.dll", "onnxruntime.dll", "scrcpy-server-v3.3.4")]
    paths += sorted(p for p in (ROOT / "web/dist").rglob("*") if p.is_file())
    if not (ROOT / "web/dist/index.html").is_file():
        raise RuntimeError("BUILD_WEB_MISSING")
    return {p.relative_to(ROOT).as_posix(): sha256(p) for p in paths}


def finish_build():
    from verify_build_dependencies import verify
    receipt = json.loads(BUILD_RECEIPT.read_text(encoding="utf-8"))
    if receipt.get("state") != "BUILDING" or not same_product_inputs(receipt["source"]):
        raise RuntimeError("BUILD_SOURCE_CHANGED")
    if receipt.get("consumed_dependencies") != verify():
        raise RuntimeError("BUILD_CONSUMED_DEPENDENCIES_CHANGED")
    receipt.update(state="BUILT", artifacts=build_artifacts(), finished_at_utc=datetime.now(timezone.utc).isoformat())
    BUILD_RECEIPT.write_text(json.dumps(receipt, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return receipt


def verified_build():
    require_committed_inputs()
    receipt = json.loads(BUILD_RECEIPT.read_text(encoding="utf-8"))
    if receipt.get("state") != "BUILT" or not same_product_inputs(receipt.get("source", {})):
        raise RuntimeError("BUILD_SOURCE_CHANGED_OR_NOT_COMPLETED")
    subprocess.run(["git", "cat-file", "-e", receipt["source"]["source_commit"] + "^{commit}"],
                   cwd=ROOT.parent, check=True, timeout=20)
    if receipt.get("artifacts") != build_artifacts():
        raise RuntimeError("BUILD_ARTIFACT_CHANGED")
    # Archives and headers are compiler inputs. The sealed binaries, web,
    # resource pack and licenses are the inputs consumed by staging.
    if not receipt.get("consumed_dependencies"):
        raise RuntimeError("BUILD_DEPENDENCY_RECEIPT_MISSING")
    return receipt


def stage(target):
    check_authoring_assets()
    build = verified_build()
    binary = ROOT / "build/Release"
    native = ROOT / ".local/native-deps"
    lock = json.loads((ROOT / "native-dependencies.lock.json").read_text(encoding="utf-8"))
    for item in lock["binaries"]:
        archive = native / "archives" / item["filename"]
        if not archive.is_file() or archive.stat().st_size != item["size"] or sha256(archive) != item["sha256"]:
            raise RuntimeError("原生依赖未完成固定哈希校验: " + item["id"])
    # The directory transaction has already acquired and journaled this empty
    # directory. Stage never claims or replaces a caller's nonempty directory.
    if not target.is_dir() or any(target.iterdir()):
        raise RuntimeError("CANDIDATE_STAGE_NOT_EMPTY")
    for name in ("automationd.exe", "wvd-capture-host.exe", "opencv_world4120.dll",
                 "onnxruntime.dll", "scrcpy-server-v3.3.4"):
        checked_copy(binary / name, target / name)
    checked_copy(ROOT / "third_party/rapidocr_core/LICENSE",
                 target / "licenses/Apache-2.0.txt")
    checked_copy(native / "ort-unpacked/onnxruntime-win-x64-1.22.1/LICENSE",
                 target / "licenses/ONNX-Runtime-LICENSE.txt")
    checked_copy(ROOT / "resources/ocr/LICENSE-MaaCommonAssets",
                 target / "licenses/MaaCommonAssets-MIT.txt")
    checked_copy(ROOT / "docs/third-party-notices.md",
                 target / "licenses/THIRD_PARTY.md")
    # Windows can retain an image handle briefly after exit; never execute inside
    # the staging directory that must be renamed immediately afterward.
    version = subprocess.run([str(binary / "automationd.exe"), "--version"], check=True,
                             capture_output=True, timeout=10).stdout.decode("utf-8").strip()
    web = ROOT / "web/dist"
    pack = ROOT / "packs/wvd"
    if not (web / "index.html").is_file() or not (pack / "manifest.json").is_file():
        raise RuntimeError("前端或资源包尚未构建")
    shutil.copytree(web, target / "web")
    shutil.copytree(pack, target / "pack")
    manifest_path = target / "pack/manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    entries = {row["path"]: row for row in manifest["files"]}
    for spec in OCR_MODELS.values():
        for name, member in spec["files"].items():
            expected = member["sha256"]
            relative = spec["bundle_directory"] + "/" + name
            checked_copy(ROOT / member["source"], target / "pack" / relative, expected)
            if relative in entries and entries[relative]["sha256"] != expected:
                raise RuntimeError("OCR 成员与资源清单冲突: " + relative)
            if relative not in entries:
                manifest["files"].append({"path": relative, "sha256": expected,
                                          "source": member["source"]})
    manifest["files"].sort(key=lambda row: row["path"])
    manifest["source_revision"] = manifest["revision"]
    identity = {"files": manifest["files"], "aliases": manifest.get("aliases", {})}
    manifest["revision"] = hashlib.sha256(json.dumps(identity, sort_keys=True,
        ensure_ascii=False, separators=(",", ":")).encode("utf-8")).hexdigest()
    for row in manifest["files"]:
        relative = Path(row["path"])
        if relative.is_absolute() or ".." in relative.parts or "\\" in row["path"] or ":" in row["path"]:
            raise RuntimeError("资源成员路径非法")
        if sha256(target / "pack" / relative) != row["sha256"]:
            raise RuntimeError("资源成员哈希不符: " + row["path"])
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    checked_copy(target / "pack/parameters/legacy-quests.json", target / "data/quest.json")
    checked_copy(ROOT / "tools/manage_service.ps1", target / "tools/manage_service.ps1")
    launcher = (
        "@echo off\r\nsetlocal\r\nchcp 65001 >nul\r\n"
        "set \"ROOT=%~dp0\"\r\n"
        "pwsh -NoProfile -ExecutionPolicy Bypass -File \"%ROOT%tools\\manage_service.ps1\" "
        "-Action Start -CandidateRoot \"%ROOT%.\" -OpenBrowser\r\n"
        "if errorlevel 1 pause\r\n"
        "endlocal\r\n"
    )
    # 批处理命令均为ASCII，UTF-8 BOM会使cmd把首行@echo识别成未知命令。
    (target / "启动WVD原生版.bat").write_bytes(launcher.encode("utf-8"))
    (target / "退出WVD原生版.bat").write_bytes(launcher.replace(
        "-Action Start", "-Action Stop").replace(" -OpenBrowser", "").encode("utf-8"))
    (target / "DELIVERY_STATUS.json").write_text(json.dumps({
        "migration_baseline": "8f61540eafa61413852c2c3a85cb81c090e2161f",
        "memory_work_package_baseline": "661069f5688253270d1b940e084ce19ceca01373",
        **build["source"],
        "build_input": build,
        "built_at_utc": datetime.now(timezone.utc).isoformat(),
        "engine": "wvd_native", "status": "BUILT_NOT_GAME_ACCEPTED",
        "exe_sha256": sha256(target / "automationd.exe"),
        "version_output": version,
        "web_index_sha256": sha256(target / "web/index.html"),
        "pack_revision": manifest["revision"],
        "resource_catalog_sha256": sha256(target / "pack/parameters/semantic-assets.json"),
        "pack_manifest_sha256": sha256(target / "pack/manifest.json"),
        "files": [{"path": p.relative_to(target).as_posix(), "sha256": sha256(p)}
                  for p in sorted(target.rglob("*")) if p.is_file()],
        "game_scope": "NOT_RUN_THIS_BUILD",
    }, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    # 同一预检入口由部署管理器在任何旧服务退出之前调用。
    validation = subprocess.run(["pwsh", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
        str(target / "tools/manage_service.ps1"), "-Action", "Validate", "-CandidateRoot", str(target)],
        capture_output=True, timeout=60)
    if validation.returncode:
        detail = (validation.stdout + validation.stderr).decode("utf-8", errors="replace")
        raise RuntimeError(f"CANDIDATE_PREFLIGHT_FAILED: exit={validation.returncode}\n{detail}")
    if verified_build() != build:
        raise RuntimeError("BUILD_CHANGED_DURING_PACKAGE")


def validate_candidate(target, *, previous=False):
    """Verify persistent candidate bytes without starting a service or game."""
    from resource_generation import _inventory
    _inventory([target])
    delivery = json.loads((target / "DELIVERY_STATUS.json").read_text(encoding="utf-8"))
    build = delivery.get("build_input", {})
    if delivery.get("engine") != "wvd_native" or delivery.get("status") != "BUILT_NOT_GAME_ACCEPTED" or \
            build.get("state") != "BUILT" or not delivery.get("files") or \
            not delivery.get("source_commit") or delivery.get("product_input_count", 0) <= 0:
        raise RuntimeError("CANDIDATE_MARKER_INVALID")
    for name in ("source_commit", "product_inputs_sha256", "product_input_count"):
        if delivery.get(name) != build.get("source", {}).get(name):
            raise RuntimeError("CANDIDATE_BUILD_IDENTITY_MISMATCH")
    digest = delivery.get("product_inputs_sha256", "")
    if len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest):
        raise RuntimeError("CANDIDATE_MARKER_INVALID")
    members = {}
    for row in delivery["files"]:
        name = row["path"]
        path = Path(name)
        if not name or path.is_absolute() or ".." in path.parts or "\\" in name or ":" in name or name in members:
            raise RuntimeError("CANDIDATE_MEMBER_PATH_INVALID")
        if not (target / path).is_file() or sha256(target / path) != row["sha256"]:
            raise RuntimeError("CANDIDATE_HASH_MISMATCH:" + name)
        members[name] = row["sha256"]
    binaries = ("automationd.exe", "wvd-capture-host.exe", "opencv_world4120.dll",
                "onnxruntime.dll", "scrcpy-server-v3.3.4")
    required = (*binaries, "web/index.html", "pack/manifest.json",
                "pack/parameters/semantic-assets.json", "data/quest.json", "tools/manage_service.ps1")
    if any(name not in members for name in required):
        raise RuntimeError("CANDIDATE_REQUIRED_MEMBER_UNRECORDED")
    for relative, identity in (("automationd.exe", "exe_sha256"), ("web/index.html", "web_index_sha256"),
                               ("pack/manifest.json", "pack_manifest_sha256"),
                               ("pack/parameters/semantic-assets.json", "resource_catalog_sha256")):
        if members[relative] != delivery.get(identity):
            raise RuntimeError("CANDIDATE_IDENTITY_HASH_MISMATCH")
    artifacts = build.get("artifacts", {})
    for name, digest in artifacts.items():
        if name.startswith("build/Release/"):
            relative = name[len("build/Release/"):]
        elif name.startswith("web/dist/"):
            relative = "web/" + name[len("web/dist/"):]
        else:
            raise RuntimeError("CANDIDATE_BUILD_ARTIFACT_PATH_INVALID")
        if members.get(relative) != digest:
            raise RuntimeError("CANDIDATE_BUILD_ARTIFACT_MISMATCH")
    if any("build/Release/" + name not in artifacts for name in binaries) or "web/dist/index.html" not in artifacts:
        raise RuntimeError("CANDIDATE_BUILD_ARTIFACT_MISSING")
    manifest = json.loads((target / "pack/manifest.json").read_text(encoding="utf-8"))
    if manifest["revision"] != delivery.get("pack_revision"):
        raise RuntimeError("CANDIDATE_PACK_REVISION_MISMATCH")
    seen = set()
    for row in manifest["files"]:
        name = "pack/" + row["path"]
        if name in seen or members.get(name) != row["sha256"]:
            raise RuntimeError("CANDIDATE_PACK_MEMBER_MISMATCH:" + name)
        seen.add(name)
    allowed = set(members) | {"DELIVERY_STATUS.json", "service-launch.json"}
    for path in target.rglob("*"):
        if path.is_file() and path.relative_to(target).as_posix() not in allowed:
            raise RuntimeError("CANDIDATE_UNRECORDED_MEMBER")


def _stage_required_bytes():
    from resource_generation import _inventory, _identity, _allocation_unit, TRANSACTION_MARGIN_BYTES
    binaries = ROOT / "build/Release"
    files = [binaries / name for name in ("automationd.exe", "wvd-capture-host.exe", "opencv_world4120.dll",
                                          "onnxruntime.dll", "scrcpy-server-v3.3.4")]
    files += [ROOT / "third_party/rapidocr_core/LICENSE", ROOT / ".local/native-deps/ort-unpacked/onnxruntime-win-x64-1.22.1/LICENSE",
              ROOT / "resources/ocr/LICENSE-MaaCommonAssets", ROOT / "docs/third-party-notices.md",
              ROOT / "tools/manage_service.ps1", ROOT / "packs/wvd/parameters/legacy-quests.json"]
    # OCR aliases intentionally count independently: stage copies each logical member.
    files += [ROOT / member["source"] for spec in OCR_MODELS.values() for member in spec["files"].values()]
    for path in files:
        if path.is_symlink() or not path.is_file():
            raise RuntimeError("CANDIDATE_SOURCE_SIZE_UNKNOWN:" + str(path))
    for path in (ROOT / "web/dist", ROOT / "packs/wvd"):
        _identity(path)  # Missing source trees are unknown, never zero-sized.
    inventory = _inventory([ROOT / "web/dist", ROOT / "packs/wvd"])
    return sum(path.stat().st_size for path in files) + inventory["logical_bytes"] + \
        (len(files) + inventory["entry_count"] + 8) * _allocation_unit(OUTPUT.parent) + TRANSACTION_MARGIN_BYTES


def release_paths():
    """A bound installation is never a packaging destination, even when offline."""
    from resource_generation import _identity, _children
    parent = OUTPUT.parent
    _identity(parent)
    installed, pending = [], []
    for path in _children(parent):
        if not (path.name.casefold().startswith("wvd-next-") or path == OUTPUT):
            continue
        _identity(path)
        (installed if os.path.lexists(path / "service-launch.json") else pending).append(path)
    if len(installed) > 1:
        raise RuntimeError("MULTIPLE_BOUND_INSTALLATIONS")
    live = installed[0] if installed else None
    target = parent / "wvd-next-stage" if live == OUTPUT else OUTPUT
    if pending and pending != [target]:
        raise RuntimeError("UNEXPECTED_RELEASE_OUTPUT")
    return live, target


def package():
    from resource_generation import directory_transaction, _mkdir_plain
    _mkdir_plain(OUTPUT.parent)
    _, target = release_paths()
    def validate(path, *, previous):
        if os.path.lexists(path / "service-launch.json") or release_paths()[1] != target:
            raise RuntimeError("CANDIDATE_BINDING_CHANGED")
        validate_candidate(path, previous=previous)
    return directory_transaction(target, stage, validate,
        root=OUTPUT.parent / ("." + OUTPUT.name + ".transactions"), kind="candidate",
        required_bytes=_stage_required_bytes, allow_initial=True)


if __name__ == "__main__":
    print(package())
