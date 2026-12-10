# Common Entry Point & ZIP Submission Guide

Every submission to **Inference-hack** (whether uploaded as a `.zip` file or linked via Git) is executed through the same standardized `entrypoint.sh` contract at the root of your project.

## Standard Commands

| Command | Purpose |
|---|---|
| `./entrypoint.sh build` | Offline build (`docker build --network=none -f Dockerfile.build`) emitting `build/server` |
| `./entrypoint.sh start` | Launches `build/server` using `PORT`, `MODELS_DIR`, `DATA_DIR`, `SINK_DIR`, `TLS_CERT_FILE`, `TLS_KEY_FILE` |
| `./entrypoint.sh reload` | Optional hot-reload model swap hook (send `SIGHUP` to `$SERVER_PID`, or exit `78` to fall back to cold restart swap) |
| `./entrypoint.sh test` | Runs `run_tests.sh` |
| `./entrypoint.sh info` | Prints JSON metadata (`entrypoint_version`, `language`, `binary`) from `hackathon.toml` |

## Packaging a `.zip` Submission

1. Keep `entrypoint.sh`, `Dockerfile.build`, `hackathon.toml`, your source (`src/`, `include/`), and vendored dependencies (`vendor/`, `dependencies/`) at the root of your project directory.
2. Exclude build artifacts and temporary data (`build/`, `.local/`, `results/`, `.venv/`).
3. Create the archive:

```bash
zip -r phase1-submission.zip . \
  -x ".git/*" "build/*" ".local/*" "results/*" ".venv/*" "kit/loadgen/target/*"
```

4. Upload `phase1-submission.zip` on the **Submit** page under **Upload ZIP**. The benchmark executor will download the archive, verify its SHA-256, run `./entrypoint.sh build` (measuring `build_time_ms`), verify `rulecheck`, measure `startup_time_ms` and `model_swap_time_ms`, run conformance + `loadgen`, and publish results to the leaderboard.
