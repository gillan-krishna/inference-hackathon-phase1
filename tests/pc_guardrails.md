# Personal-PC Crash-Prevention Guardrails

Operational safety defaults for developing and benchmarking on the team's personal Windows + Docker Desktop / WSL 2 workstation without starving or crashing the host OS.

## 1. Host Baseline
- **CPU**: 20 logical CPUs
- **RAM**: ~31.7 GiB physical memory
- **Disk**: ~85 GiB free SSD space

Unconstrained parallel C/Rust builds, full 7 GiB entity stores, or uncapped Docker containers can exhaust WSL 2 memory and trigger host freezes or OOM kills.

## 2. Mandatory WSL 2 Cap (Before Starting Docker Desktop)
Create or update `%UserProfile%\.wslconfig` on Windows before launching Docker Desktop so WSL 2 cannot consume all 31.7 GiB of host RAM or all 20 CPUs:

```ini
[wsl2]
processors=8
memory=8GB
swap=2GB
```

Restart WSL (`wsl --shutdown`) after editing `.wslconfig` so the limits take effect.

## 3. Build, Runtime, and Dev-Wrapper Guardrails
- **Compile cap**: Limit parallel compilation to 4 jobs (`make -j4`, `CARGO_BUILD_JOBS=4`, and `docker build --cpu-quota=400000`).
- **Runtime defaults**: Cap server memory and worker threads during local dev:
  - `SERVER_MAX_WORKERS=4`
  - `SERVER_MEM_MB=128` for functional/conformance runs (`512` for `quick-qualify`)
- **Docker caps (`tests/safe_dev.sh`)**:
  - `SAFE_CPUS="0-3"` (4 of 20 logical CPUs for server containers)
  - `SAFE_LOADGEN_CPUS="4-7"` (isolated 4 CPUs for `loadgen`)
  - `SAFE_MEM="2g"` (`4g` only for `quick-qualify`)
  - `SAFE_THREADS=4`, `SAFE_WARMUP=2`, `SAFE_DURATION=10`
- **Small dev entity store**: Use `--entities 50000` (~40 MiB store in `.local/safe-data`) instead of the full 3.5–5M (~7 GiB) store during iterative development.
- **Cleanup traps**: `tests/safe_dev.sh` registers `trap cleanup EXIT` to remove any lingering `safe-dev-*` containers on normal exit or interruption, and exposes `tests/safe_dev.sh cleanup`.

## 4. Official Phase 1 `p1score` Runs
When running the official Phase 1 `p1score` evaluation (or full-scale `kit/qualify.py` verification):
- Run in a **dedicated clean session** with unnecessary background apps closed.
- Plug in **AC power** (disable battery/thermal throttling profiles).
- Verify the **4 GiB sandbox** limit (`--memory 4g --memory-swap 4g`) and ensure sufficient free disk space before generating any large entity store.
