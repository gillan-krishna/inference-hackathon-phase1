#!/usr/bin/env python3
"""Deterministic, lean, self-verifying ZIP packager for Inference-hack submissions.

Prevents all known packaging failures:
  1. Archive bloat (excludes .git, kit, results, build, transcripts, non-x86_64/MCU code, tests/IDE/docs).
  2. IST->UTC ZIP timestamp skew (pins all entries to 2025-01-01 00:00:00 UTC).
  3. Missing POSIX +x bits on entrypoint.sh / run_tests.sh / *.sh (sets 0o755 in external_attr).
  4. CRLF line endings in shell scripts or Dockerfile.build (fails fast before packing).
  5. WolfSSL autotools / make all-am missing-target errors (preserves *.am/*.in/*.ac/*.m4 and
     emits 0-byte stubs for non-build subdirectories).
  6. Unverified uploads (extracts to a clean /tmp dir and runs ./entrypoint.sh test + build).

Usage:
  python3 tools/package_submission.py --output phase1-submission.zip
  python3 tools/package_submission.py --output phase2-submission.zip --skip-docker
"""

import argparse
import hashlib
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import zipfile

SKIP_TOP = {
    ".git",
    "build",
    ".local",
    "results",
    ".venv",
    "kit",
    "transcripts",
    "docs",
    "hints",
    "tools",
}

STUB_WOLF_DIRS = {
    "IDE",
    "tests",
    "certs",
    "doc",
    "scripts",
    "wrapper",
    "examples",
    "linuxkm",
    "mqx",
    "testsuite",
    "mcapi",
    "mplabx",
    "rpm",
    "debian",
    "zephyr",
    "cmake",
    "bazel",
    "docker",
    "cyassl",
}

KEEP_META_EXTS = (".am", ".in", ".ac", ".m4")
SKIP_WC_SRC_PREFIXES = ("sp_arm", "sp_riscv", "sp_cortexm", "sp_dsp")
FIXED_UTC_TIME = (2025, 1, 1, 0, 0, 0)


def check_lf_line_endings(root_dir: str) -> None:
    """Fail fast if any required script or Dockerfile has CRLF line endings."""
    must_be_lf = ["entrypoint.sh", "run_tests.sh", "Dockerfile.build", "Makefile"]
    for rel in must_be_lf:
        p = os.path.join(root_dir, rel)
        if os.path.isfile(p):
            data = open(p, "rb").read()
            if b"\r\n" in data:
                raise RuntimeError(f"CRLF line endings detected in {rel}; convert to LF first.")


def build_zip(root_dir: str, out_path: str) -> str:
    check_lf_line_endings(root_dir)
    out_abs = os.path.abspath(out_path)

    with zipfile.ZipFile(out_abs, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for root, dirs, files in os.walk(root_dir):
            rel_root = os.path.relpath(root, root_dir).replace("\\", "/")
            if rel_root == ".":
                dirs[:] = sorted(d for d in dirs if d not in SKIP_TOP)
            else:
                dirs[:] = sorted(d for d in dirs if d != ".git")

            parts = rel_root.split("/")
            in_stub = (
                (len(parts) >= 3 and parts[0] == "dependencies" and parts[1] == "wolfssl" and parts[2] in STUB_WOLF_DIRS)
                or (len(parts) >= 4 and parts[0] == "dependencies" and parts[1] == "wolfssl" and parts[2] == "wolfcrypt" and parts[3] in ("test", "benchmark"))
                or (len(parts) >= 5 and parts[0] == "dependencies" and parts[1] == "wolfssl" and parts[2] == "wolfcrypt" and parts[3] == "src" and parts[4] == "port")
                or (len(parts) >= 3 and parts[0] == "dependencies" and parts[1] in ("ngtcp2", "nghttp3") and parts[2] in ("tests", "examples", "doc", "third-party"))
            )

            for fname in sorted(files):
                if fname.endswith(".zip") or fname.endswith(".asm"):
                    continue
                full_p = os.path.join(root, fname)
                if os.path.abspath(full_p) == out_abs:
                    continue
                arc = os.path.relpath(full_p, root_dir).replace("\\", "/")

                if in_stub:
                    data = open(full_p, "rb").read() if fname.endswith(KEEP_META_EXTS) else b""
                elif rel_root == "dependencies/wolfssl/wolfcrypt/src" and fname.startswith(SKIP_WC_SRC_PREFIXES):
                    data = b""
                else:
                    data = open(full_p, "rb").read()

                zi = zipfile.ZipInfo(arc, date_time=FIXED_UTC_TIME)
                zi.compress_type = zipfile.ZIP_DEFLATED
                mode = 0o755 if fname.endswith(".sh") else 0o644
                zi.external_attr = (stat.S_IFREG | mode) << 16
                zf.writestr(zi, data)

    h = hashlib.sha256()
    with open(out_abs, "rb") as fp:
        for chunk in iter(lambda: fp.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_zip(zip_path: str, run_docker: bool) -> None:
    tmp_dir = tempfile.mkdtemp(prefix="verify_sub_")
    try:
        subprocess.run(["unzip", "-q", zip_path, "-d", tmp_dir], check=True)
        subprocess.run(["./entrypoint.sh", "test"], cwd=tmp_dir, check=True)
        if run_docker:
            subprocess.run(["./entrypoint.sh", "build"], cwd=tmp_dir, check=True)
            srv = os.path.join(tmp_dir, "build", "server")
            if not os.path.isfile(srv):
                raise RuntimeError("entrypoint.sh build did not produce build/server")
            sz = os.path.getsize(srv)
            print(f"[verify] PASS offline Docker build -> build/server ({sz:,} bytes)")
        else:
            print("[verify] PASS ./entrypoint.sh test (Docker build skipped)")
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser(description="Package and verify a lean Inference-hack submission ZIP.")
    ap.add_argument("--output", default="phase1-submission.zip", help="Output ZIP filename")
    ap.add_argument("--skip-docker", action="store_true", help="Skip offline Docker build verification")
    args = ap.parse_args()

    root_dir = os.getcwd()
    sha = build_zip(root_dir, args.output)
    sz_mib = os.path.getsize(args.output) / (1024 * 1024)
    print(f"[package] Created {args.output}: {sz_mib:.2f} MiB  sha256={sha[:12]}")

    if sz_mib > 20.0:
        print(f"[package] WARNING: Archive is {sz_mib:.2f} MiB (> 20 MiB); check for accidental bloat.", file=sys.stderr)

    verify_zip(args.output, run_docker=not args.skip_docker)
    return 0


if __name__ == "__main__":
    sys.exit(main())
