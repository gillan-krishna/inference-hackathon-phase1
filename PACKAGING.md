# Submission Packaging Runbook (Phase 1 & Phase 2)

Never build a submission `.zip` manually with ad-hoc `zip -r .` commands. Always use the deterministic, self-verifying packager:

```powershell
# Phase 1 (from branch main)
wsl python3 tools/package_submission.py --output phase1-tiny.zip

# Phase 2 (from branch phase2)
wsl python3 tools/package_submission.py --output phase2-tiny.zip
```

## Non-Negotiable Packaging Rules (Mistakes This Script Prevents)

1. **Never ship non-build repo bloat (`84 MiB` → `~12 MiB`):**
   - Exclude `.git/`, `build/`, `.local/`, `results/`, `.venv/`, `kit/`, `transcripts/`, `docs/`, `hints/`, `tools/`, and nested `dependencies/*/.git/`.
   - **Keep `tests/`** (~144 KB) because `./entrypoint.sh test` (`run_tests.sh`) checks `tests/hillclimb/*`.
   - In `dependencies/wolfssl/`, `dependencies/ngtcp2/`, and `dependencies/nghttp3/`, replace non-build directories (`IDE/`, `tests/`, `certs/`, `doc/`, `scripts/`, `examples/`, `wolfcrypt/test/`, `wolfcrypt/benchmark/`, `wolfcrypt/src/port/`) and non-`x86_64` files (`sp_arm*`, `sp_riscv*`, `sp_cortexm*`, `sp_dsp*`, `*.asm`) with **0-byte stubs** while keeping all `*.am`, `*.in`, `*.ac`, and `*.m4` files intact so `autoreconf -fi` and `make all-am` succeed cleanly.
2. **Never use local Windows timestamps in ZIP entries:**
   - Windows local time (e.g. `UTC+5:30`) written as a ZIP DOS timestamp extracts 5.5 hours in the future inside UTC Linux containers (`mark-2-12c`), causing `./configure` to fail with `newly created file is older than distributed files!`.
   - `tools/package_submission.py` pins every entry to `2025-01-01 00:00:00` UTC.
3. **Always preserve POSIX `+x` bits and LF line endings:**
   - Every `*.sh` entry (`entrypoint.sh`, `run_tests.sh`) is written with `0o755` POSIX permissions and checked for CRLF (`\r\n`) before packing.
4. **Never upload an unverified ZIP:**
   - `tools/package_submission.py` automatically extracts the generated ZIP to a clean `/tmp` directory and runs `./entrypoint.sh test` + offline `./entrypoint.sh build` (`docker build --network=none -f Dockerfile.build`) before reporting success.
5. **Pre-upload checklist:**
   - Confirm `git branch` is `main` (Phase 1) or `phase2` (Phase 2).
   - Confirm `wsl make analyze` passes with 0 warnings.
   - Confirm `phase*-tiny.zip` size is `< 15 MiB`.
   - For Git / EvalAI submissions, keep full `transcripts/` and `results/` committed in Git (they are excluded only from the benchmark executor ZIP).
