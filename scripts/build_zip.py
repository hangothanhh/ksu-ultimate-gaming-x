#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic KernelSU module ZIP packager for KSU Ultimate Gaming X."""

from __future__ import annotations

import argparse
import hashlib
import os
import stat
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MODULE_DIR = ROOT / "module"
DIST_DIR = ROOT / "dist"
LOCAL_DIR = ROOT / "local"
ZIP_NAME = "KSU-Ultimate-Gaming-X-v1.0.0.zip"
INTERNAL_ZIP_NAME = "KSU-Ultimate-Gaming-X-v1.0.0-INTERNAL-EXTENDED.zip"
EXTENDED_REL_FILES = {"data/devices_extended.tsv", "data/devices_extended.list"}

TEXT_EXTS = {
    ".sh", ".prop", ".tsv", ".json", ".conf", ".list",
    ".html", ".css", ".js", ".md", ".txt",
}
EXEC_FILES = {
    "customize.sh",
    "post-fs-data.sh",
    "service.sh",
    "action.sh",
    "uninstall.sh",
    "bin/kgxctl",
    "bin/kgx-core",
    "bin/gaming_daemon.sh",
    "META-INF/com/google/android/update-binary",
}

FIXED_DATE_TIME = (2026, 11, 22, 0, 0, 0)


def is_executable(rel_posix: str) -> bool:
    if rel_posix in EXEC_FILES:
        return True
    if rel_posix.startswith("lib/") and rel_posix.endswith(".sh"):
        return True
    if rel_posix.startswith("bin/"):
        return True
    return False


def is_text_file(rel_posix: str) -> bool:
    name = rel_posix.rsplit("/", 1)[-1]
    if name in {"kgxctl", "update-binary", "updater-script"}:
        return True
    return Path(name).suffix.lower() in TEXT_EXTS


def build_zip(internal_extended: bool = False) -> Path:
    if not MODULE_DIR.is_dir():
        raise RuntimeError(f"Module directory not found: {MODULE_DIR}")

    if internal_extended:
        ext_tsv = MODULE_DIR / "data" / "devices_extended.tsv"
        if not ext_tsv.is_file():
            raise RuntimeError(f"Internal extended catalog not found: {ext_tsv}")
        out_dir = LOCAL_DIR
        out_name = INTERNAL_ZIP_NAME
    else:
        out_dir = DIST_DIR
        out_name = ZIP_NAME

    out_dir.mkdir(parents=True, exist_ok=True)
    zip_path = out_dir / out_name
    sha_path = out_dir / f"{out_name}.sha256"

    all_dirs: set[str] = set()
    all_files: list[Path] = []
    for p in sorted(MODULE_DIR.rglob("*")):
        rel = p.relative_to(MODULE_DIR).as_posix()
        if rel == "system.prop":
            raise RuntimeError("module/system.prop must not be pre-baked; customize.sh/spoof.sh creates it dynamically.")
        if rel == "webroot" or rel.startswith("webroot/"):
            raise RuntimeError("module/webroot must not exist; UI moved to standalone Rust Companion APK.")
        if not internal_extended and rel in EXTENDED_REL_FILES:
            continue
        if p.is_dir():
            all_dirs.add(rel)
        elif p.is_file():
            all_files.append(p)
            parts = rel.split("/")[:-1]
            for i in range(1, len(parts) + 1):
                all_dirs.add("/".join(parts[:i]))

    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for d in sorted(all_dirs):
            zi = zipfile.ZipInfo(d.rstrip("/") + "/", date_time=FIXED_DATE_TIME)
            zi.create_system = 3  # UNIX
            zi.external_attr = ((stat.S_IFDIR | 0o755) << 16) | 0x10
            zf.writestr(zi, b"")

        for f in sorted(all_files, key=lambda p: p.relative_to(MODULE_DIR).as_posix()):
            rel = f.relative_to(MODULE_DIR).as_posix()
            raw = f.read_bytes()
            if is_text_file(rel):
                raw = raw.replace(b"\r\n", b"\n")
                if raw.startswith(b"\xef\xbb\xbf"):
                    raw = raw[3:]

            mode = 0o755 if is_executable(rel) else 0o644
            zi = zipfile.ZipInfo(rel, date_time=FIXED_DATE_TIME)
            zi.create_system = 3  # UNIX
            zi.external_attr = (stat.S_IFREG | mode) << 16
            zi.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(zi, raw)
            print(f"  + {rel:<52} mode={oct(mode)} size={len(raw)}")

        for legal_name in ("LICENSE", "NOTICE"):
            legal_path = ROOT / legal_name
            if not legal_path.is_file():
                raise RuntimeError(f"Required legal file missing for ZIP packaging: {legal_path}")
            raw_legal = legal_path.read_bytes().replace(b"\r\n", b"\n")
            if raw_legal.startswith(b"\xef\xbb\xbf"):
                raw_legal = raw_legal[3:]
            zi = zipfile.ZipInfo(legal_name, date_time=FIXED_DATE_TIME)
            zi.create_system = 3  # UNIX
            zi.external_attr = (stat.S_IFREG | 0o644) << 16
            zi.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(zi, raw_legal)
            print(f"  + {legal_name:<52} mode={oct(0o644)} size={len(raw_legal)}")

    digest = hashlib.sha256(zip_path.read_bytes()).hexdigest()
    sha_path.write_text(f"{digest}  {out_name}\n", encoding="utf-8", newline="\n")

    print(f"\nBuilt: {zip_path} ({zip_path.stat().st_size} bytes)")
    print(f"SHA256: {digest}")
    if internal_extended:
        print("[INTERNAL ONLY - DO NOT UPLOAD TO RELEASES]")
    return zip_path


if __name__ == "__main__":
    try:
        parser = argparse.ArgumentParser(description="Package KSU Ultimate Gaming X KernelSU ZIP")
        parser.add_argument(
            "--internal-extended",
            action="store_true",
            help="Bundle gitignored devices_extended.tsv into local/*-INTERNAL-EXTENDED.zip (never dist/)",
        )
        args = parser.parse_args()
        build_zip(internal_extended=args.internal_extended)
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
