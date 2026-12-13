"""Verify dependency bytes against the archive and its locked content digest."""

import hashlib
import json
from pathlib import Path
import os
import stat
import shutil
import tempfile


def manifest_digest(manifest):
    return hashlib.sha256(json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def tree_identity(root):
    root = Path(root)
    files = {}
    pending = [root]
    if root.is_symlink() or root.is_junction():
        raise RuntimeError("DEPENDENCY_LINK_FORBIDDEN: " + str(root))
    while pending:
        with os.scandir(pending.pop()) as entries:
            for entry in entries:
                info = entry.stat(follow_symlinks=False)
                if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400:
                    raise RuntimeError("DEPENDENCY_LINK_FORBIDDEN: " + entry.path)
                if stat.S_ISDIR(info.st_mode):
                    pending.append(entry.path)
                elif stat.S_ISREG(info.st_mode) and entry.name not in {".verified", ".content-manifest.json"}:
                    with open(entry.path, "rb") as stream:
                        digest = hashlib.file_digest(stream, "sha256").hexdigest()
                    files[Path(entry.path).relative_to(root).as_posix()] = {"bytes": info.st_size, "sha256": digest}
    if not files:
        raise RuntimeError("DEPENDENCY_TREE_EMPTY")
    return files


def require_identity(target, actual, expected):
    if actual == expected:
        return
    missing = sorted(expected.keys()-actual.keys())
    extra = sorted(actual.keys()-expected.keys())
    changed = sorted(key for key in expected.keys() & actual.keys() if expected[key] != actual[key])
    raise RuntimeError("DEPENDENCY_CONSUMED_BYTES_CHANGED:" + str(target) + ":" + json.dumps({
        "missing_count":len(missing),"extra_count":len(extra),"changed_count":len(changed),
        "missing":missing[:8],"extra":extra[:8],"changed":changed[:8]},ensure_ascii=False))


def verify_consumed_tree(archive, archive_hash, target, extract, marker, *, readonly=False, consumed=None, locked_digest=None):
    """Hash actual bytes, never trust a marker or an unpacked manifest.

    Existing trees are read-only until fully verified. A modified tree is refused,
    never silently repaired while a compiler or another candidate may consume it.
    """
    target = Path(target)
    def identity(root):
        files = tree_identity(root)
        return files if consumed is None else {name: value for name, value in files.items() if consumed(name)}
    if readonly and not target.is_dir():
        raise RuntimeError("DEPENDENCY_CONSUMED_TREE_MISSING:" + str(target))
    target.parent.mkdir(parents=True, exist_ok=True)
    with archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != archive_hash:
            raise RuntimeError("DEPENDENCY_ARCHIVE_CHANGED")
    def checked_manifest(files):
        if marker not in files:
            raise RuntimeError("DEPENDENCY_LAYOUT_INVALID")
        result = {"schema": 1, "archive_sha256": archive_hash, "files": files}
        if locked_digest is not None and manifest_digest(result) != locked_digest:
            raise RuntimeError("DEPENDENCY_CONSUMED_BYTES_CHANGED:" + str(target))
        return result

    if locked_digest is not None and target.exists():
        return checked_manifest(identity(target))
    staging = Path(tempfile.mkdtemp(prefix="verified-extract-", dir=target.parent))
    published = False
    try:
        extract(archive, staging)
        if not (staging / marker).is_file():
            raise RuntimeError("DEPENDENCY_LAYOUT_INVALID")
        expected = identity(staging)
        manifest = checked_manifest(expected)
        if target.exists():
            if target.is_symlink():
                raise RuntimeError("DEPENDENCY_LINK_FORBIDDEN")
            require_identity(target,identity(target),expected)
        else:
            staging.rename(target)
            published = True
        if readonly:
            return manifest
        temporary = target / ".content-manifest.json.tmp"
        try:
            temporary.write_text(json.dumps(manifest, sort_keys=True, separators=(",", ":")) + "\n", encoding="utf-8")
            temporary.replace(target / ".content-manifest.json")
        finally:
            if temporary.exists():
                temporary.unlink()
        return manifest
    finally:
        # Only this call's fresh, reconstructible staging tree may be removed.
        if not published and staging.exists():
            shutil.rmtree(staging)
