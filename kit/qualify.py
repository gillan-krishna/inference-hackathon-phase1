#!/usr/bin/env python3
"""Measure the nginx baseline and your server on this machine, then compare.

This is the local form of the Phase 1 qualification rule: the organisers never
publish fixed baseline numbers, because the baseline is only meaningful on the
machine where your server is measured. This script builds the same pinned
nginx image the organisers use, runs it and your binary under the same 4 GiB
sandbox at 1, 2 and 4 cores, and compares throughput, p50 and p99.

You qualify locally when your server beats the baseline by at least 20% on
**all three** metrics at **every** core count:

    throughput  yours >= 1.20 * baseline
    p50         yours <= baseline / 1.20
    p99         yours <= baseline / 1.20

It also runs the conformance suite and the slow-client comparison, and reports
the error-rate and legacy-protocol gates. The official session uses the signed
p1score binary and more rounds. This script is for practice and for checking a
change before you submit.

Usage:
    kit/qualify.py --binary build/server
    kit/qualify.py --binary build/server --entities 4000000 --duration 120
    kit/qualify.py --binary build/server --python .venv/bin/python

The baseline image is built from kit/baseline-nginx. The entity store is made
once in .local/data and reused by both the baseline and your server, so the
comparison is fair. Nothing here is uploaded.
"""
import argparse
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
SAMPLE = HERE / "sample"
BASELINE = HERE / "baseline-nginx"
DEFAULT_DATA = ROOT / ".local" / "data"
QUALIFY_RATIO = 1.20
QUALIFY_METRICS = ("throughput", "p50", "p99")
SLO_P99_US_BY_CORES = {1: 100_000, 2: 75_000, 4: 50_000}
SLO_ERROR_RATE = 0.001


def sh(cmd, check=True, **kw):
    """Run a command and return the completed process."""
    assert cmd, "a command is required"
    assert isinstance(cmd, list), "commands are argument lists"
    res = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if check and res.returncode != 0:
        raise RuntimeError("%s failed: %s" % (" ".join(cmd), res.stderr.strip()[-800:]))
    return res


def docker(*args, check=True):
    """Run docker with the given arguments."""
    assert args, "docker needs arguments"
    assert all(isinstance(a, str) for a in args), "docker arguments are strings"
    return sh(["docker"] + list(args), check=check)


def cpu_count(cpus):
    """Number of CPUs in a cpuset string such as 0-3,8."""
    assert isinstance(cpus, str) and cpus
    assert len(cpus) <= 4096
    n = 0
    for part in cpus.split(","):
        a, _, b = part.partition("-")
        n += int(b or a) - int(a) + 1
    assert n > 0
    return n


def engine_cpus():
    """CPUs available to the Docker engine, or the host count as a fallback."""
    res = docker("info", "--format", "{{.NCPU}}", check=False)
    try:
        n = int(res.stdout.strip())
    except ValueError:
        n = os.cpu_count() or 1
    assert n >= 1
    assert n <= 4096
    return n


def layout(cores, n):
    """Server and load-generator cpusets for one core count.

    The server gets whole CPUs first. When the engine has at least one CPU
    left, the load generator gets the rest; otherwise both share all CPUs,
    exactly as the official scorer does on a small machine.
    """
    assert cores >= 1 and n >= 1
    assert cores <= 64 and n <= 4096
    if cores + 1 <= n:
        server = "0" if cores == 1 else "0-%d" % (cores - 1)
        loadgen = "%d-%d" % (cores, n - 1) if cores < n - 1 else str(cores)
        return server, loadgen, False
    server = "0" if cores == 1 else "0-%d" % (min(cores, n) - 1)
    loadgen = "0" if n == 1 else "0-%d" % (n - 1)
    return server, loadgen, True


def build_baseline(tag):
    """Build the pinned nginx baseline image from kit/baseline-nginx."""
    assert BASELINE.is_dir()
    assert tag
    docker("build", "-q", "--platform", "linux/amd64", "-t", tag, str(BASELINE))
    return tag


def build_candidate(binary, tag):
    """Wrap the static candidate binary in a scratch image."""
    assert Path(binary).is_file()
    assert tag
    ctx = Path(tempfile.mkdtemp(prefix="qualify-img-"))
    try:
        shutil.copy(binary, ctx / "server")
        os.chmod(ctx / "server", 0o555)
        (ctx / "tmp").mkdir()
        (ctx / "Dockerfile").write_text(
            "FROM scratch\nCOPY --chmod=555 server /server\nCOPY tmp /tmp\n"
            "USER 10001:10001\nENTRYPOINT [\"/server\"]\n")
        docker("build", "-q", "--platform", "linux/amd64", "-t", tag, str(ctx))
    finally:
        shutil.rmtree(ctx, ignore_errors=True)
    return tag


def make_store(data, entities):
    """Create the entity store and key file once, then reuse them."""
    assert entities > 0
    assert str(data)
    meta = data / ".entities"
    have = int(meta.read_text()) if meta.is_file() and meta.read_text().strip() else 0
    if have == entities and (data / "entities.store").is_file() and (data / "entities.keys").is_file():
        return
    sh([sys.executable, str(HERE / "make_store.py"), str(data), "--entities", str(entities)])
    meta.write_text(str(entities) + "\n")


def make_certs(out):
    """Create a fresh CA and server certificate for this run."""
    assert out
    assert Path(out).name
    sh([str(HERE / "make_certs.sh"), str(out)])


def start(image, name, args, server_cpus, loadgen_cpus, certs, data, sinks, models):
    """Start one server container and return its name."""
    assert image and name
    assert Path(certs).is_dir() and Path(data).is_dir()
    docker("rm", "-f", name, check=False)
    sinks.mkdir(parents=True, exist_ok=True)
    os.chmod(sinks, 0o777)
    cmd = ["run", "-d", "--name", name, "--platform", "linux/amd64",
           "--cpuset-cpus", server_cpus, "--memory", args.memory,
           "--memory-swap", args.memory, "--pids-limit", "4096",
           "--read-only", "--tmpfs", "/tmp:size=256m,mode=1777",
           "--cap-drop", "ALL", "--security-opt", "no-new-privileges",
           "--ulimit", "nofile=1048576:1048576", "--user", "10001:10001",
           "-p", "127.0.0.1:%d:8443/udp" % args.port,
           "-e", "PORT=8443", "-e", "MODELS_DIR=/models",
           "-e", "TLS_CERT_FILE=/certs/server.crt",
           "-e", "TLS_KEY_FILE=/certs/server.key",
           "-e", "DATA_DIR=/data", "-e", "SINK_DIR=/sinks",
           "-v", "%s:/models:ro" % models.resolve(),
           "-v", "%s:/certs:ro" % Path(certs).resolve(),
           "-v", "%s:/data:ro" % data.resolve(),
           "-v", "%s:/sinks" % sinks.resolve(),
           image]
    docker(*cmd)
    return name


def wait_ready(args, ca):
    """Wait for /healthz over HTTP/3; return seconds, or None on timeout."""
    assert args.loadgen and ca
    assert args.port > 0
    target = "127.0.0.1:%d" % args.port
    started = time.monotonic()
    while time.monotonic() - started < 30.0:
        res = sh([args.loadgen, "--mode", "probe", "--ca", str(ca), "--target", target,
                  "--timeout", "1", "--threads", "1"], check=False)
        if res.returncode == 0:
            return round(time.monotonic() - started, 3)
        time.sleep(0.1)
    return None


def loadgen(args, ca, data, corpus, extra):
    """Run the load generator and parse its JSON result."""
    assert args.loadgen and ca and corpus
    assert data
    cmd = [args.loadgen, "--ca", str(ca), "--target", "127.0.0.1:%d" % args.port,
           "--corpus", str(corpus), "--threads", str(args.loadgen_threads),
           "--legacy-per-sec", str(args.legacy_per_sec),
           "--entities", str(data / "entities.keys"),
           "--entity-mix", "0.7,20000,0.01", "--entity-seed", "1"] + [str(x) for x in extra]
    if shutil.which("taskset"):
        cmd = ["taskset", "-c", args.loadgen_cpus] + cmd
    res = sh(cmd, check=False)
    if res.returncode != 0:
        raise RuntimeError("loadgen failed: " + res.stderr[-800:])
    return json.loads(res.stdout)


def capacity(args, ca, data, corpus, cores):
    """Small capacity search with the official per-core p99 SLO."""
    assert cores >= 1
    assert args.cap_start > 0 and args.cap_max >= args.cap_start
    slo = SLO_P99_US_BY_CORES.get(cores, 50_000)
    best = 0
    users = args.cap_start
    while users <= args.cap_max:
        r = loadgen(args, ca, data, corpus,
                    ["--mode", "capacity", "--users", users, "--think-ms", "50-150",
                     "--warmup", "3", "--duration", str(args.cap_step)])
        ok = r["latency_us"]["p99"] <= slo and r["error_rate"] <= SLO_ERROR_RATE
        print("    capacity %6d users: %s p99=%dus" % (
            users, "ok" if ok else "FAIL", r["latency_us"]["p99"]), flush=True)
        if not ok:
            break
        best = users
        users *= 2
    return best


def bench_one(role, image, cores, args, certs, data, models, out):
    """Run one image at one core count; return its metrics."""
    assert role in ("baseline", "candidate") and cores >= 1
    assert args.engine_cpus >= 1 and image
    name = "qualify-%s-%dc-%d" % (role, cores, os.getpid())
    sinks = out / ("sinks-%s-%dc" % (role, cores))
    server_cpus, loadgen_cpus, shared = layout(cores, args.engine_cpus)
    args.loadgen_cpus = loadgen_cpus
    args.loadgen_threads = cpu_count(loadgen_cpus)
    print("  %s, %d core(s): server=%s loadgen=%s%s" % (
        role, cores, server_cpus, loadgen_cpus, " (shared)" if shared else ""), flush=True)
    start(image, name, args, server_cpus, loadgen_cpus, certs, data, sinks, models)
    try:
        ready = wait_ready(args, certs / "ca.pem")
        if ready is None:
            raise RuntimeError("%s at %d core(s) did not become healthy" % (role, cores))
        extra = ["--connections", str(args.connections), "--slow", str(args.slow),
                 "--warmup", str(args.warmup), "--duration", str(args.duration)]
        r = loadgen(args, certs / "ca.pem", data, SAMPLE / "corpus.bin", extra)
        metrics = {
            "throughput_rps": r["throughput_rps"],
            "p50_us": r["latency_us"]["p50"],
            "p99_us": r["latency_us"]["p99"],
            "error_rate": r["error_rate"],
            "legacy_accepted": r.get("failures", {}).get("legacy_accepted", 0),
            "ready_s": ready,
        }
        if args.capacity:
            metrics["capacity_users"] = capacity(args, certs / "ca.pem", data,
                                                 SAMPLE / "corpus.bin", cores)
        return metrics
    finally:
        docker("stop", "-t", "10", name, check=False)
        logs = docker("logs", name, check=False)
        (out / ("%s-%dc.log" % (role, cores))).write_text((logs.stdout + logs.stderr)[-2_000_000:])
        docker("rm", "-f", name, check=False)


def conformance(image, cores, args, certs, data, models, out):
    """Run the MUST/SHOULD conformance suite against the candidate once."""
    assert image and cores >= 1
    assert Path(certs).is_dir() and data.is_dir()
    name = "qualify-conf-%d" % os.getpid()
    sinks = out / "sinks-conformance"
    server_cpus, loadgen_cpus, _ = layout(cores, args.engine_cpus)
    args.loadgen_cpus = loadgen_cpus
    args.loadgen_threads = cpu_count(loadgen_cpus)
    start(image, name, args, server_cpus, loadgen_cpus, certs, data, sinks, models)
    try:
        ready = wait_ready(args, certs / "ca.pem")
        if ready is None:
            return {"must_fail": ["C1"], "should_passed": 0}
        path = out / "conformance.json"
        cmd = [args.python, str(HERE / "conformance.py"),
               "--host", "127.0.0.1", "--port", str(args.port),
               "--ca", str(certs / "ca.pem"),
               "--manifest", str(models / "manifest.json"),
               "--corpus", str(SAMPLE / "corpus.jsonl"),
               "--store", str(data / "entities.store"),
               "--sinks", str(sinks), "--json", str(path)]
        res = sh(cmd, check=False)
        (out / "conformance.txt").write_text(res.stdout + res.stderr)
        if not path.is_file():
            print("  conformance suite did not run; install kit/requirements.txt "
                  "and pass --python <venv>/bin/python", flush=True)
            return {"must_fail": ["suite"]}
        return json.loads(path.read_text())
    finally:
        docker("stop", "-t", "10", name, check=False)
        docker("rm", "-f", name, check=False)


def slow_compare(image, cores, args, certs, data, models, out):
    """Closed-loop throughput with and without 64 slow clients."""
    assert image and cores >= 1
    assert args.connections > 0
    name = "qualify-slow-%d" % os.getpid()
    sinks = out / "sinks-slow"
    server_cpus, loadgen_cpus, _ = layout(cores, args.engine_cpus)
    args.loadgen_cpus = loadgen_cpus
    args.loadgen_threads = cpu_count(loadgen_cpus)
    start(image, name, args, server_cpus, loadgen_cpus, certs, data, sinks, models)
    try:
        if wait_ready(args, certs / "ca.pem") is None:
            return 0.0
        base = loadgen(args, certs / "ca.pem", data, SAMPLE / "corpus.bin",
                       ["--connections", str(args.connections), "--warmup", "3",
                        "--duration", str(args.slow_check_s)])
        with_slow = loadgen(args, certs / "ca.pem", data, SAMPLE / "corpus.bin",
                            ["--connections", str(args.connections), "--slow", str(args.slow),
                             "--warmup", "3", "--duration", str(args.slow_check_s)])
        return with_slow["throughput_rps"] / base["throughput_rps"] if base["throughput_rps"] else 0.0
    finally:
        docker("stop", "-t", "10", name, check=False)
        docker("rm", "-f", name, check=False)


def ratios(base, cand):
    """Ratios where >1.0 means the candidate is better on that metric."""
    assert base and cand
    assert len(QUALIFY_METRICS) == 3
    out = {}
    for key in QUALIFY_METRICS:
        b = base["throughput_rps"] if key == "throughput" else base["%s_us" % key]
        c = cand["throughput_rps"] if key == "throughput" else cand["%s_us" % key]
        if not b or not c:
            out[key] = 0.0
        elif key == "throughput":
            out[key] = c / b
        else:
            out[key] = b / c
    return out


def summarise(base, cand, cores):
    """Compare every core count and return the qualification result."""
    assert base and cand and cores
    assert all(str(c) in base and str(c) in cand for c in cores)
    per_core = {}
    qualified = True
    products = []
    for c in cores:
        r = ratios(base[str(c)], cand[str(c)])
        ok = all(r[k] >= QUALIFY_RATIO for k in QUALIFY_METRICS)
        qualified = qualified and ok
        per_core[str(c)] = {"ratios": {k: round(v, 4) for k, v in r.items()},
                            "qualified": ok}
        products.extend(r.values())
    index = math.exp(sum(math.log(max(v, 1e-9)) for v in products) / len(products))
    return {"qualified": qualified, "per_core": per_core,
            "performance_index": round(index, 4),
            "excess_over_bar": round(max(0.0, index - QUALIFY_RATIO), 4)}


def print_report(result, cores):
    """Print the comparison table and the verdict."""
    assert result and cores
    assert all(str(c) in result["per_core"] for c in cores)
    print("\n| Cores | Throughput | p50 | p99 | Qualified |")
    print("|---:|---:|---:|---:|---|")
    for c in cores:
        r = result["per_core"][str(c)]["ratios"]
        print("| %d | %.2fx | %.2fx | %.2fx | %s |" % (
            c, r["throughput"], r["p50"], r["p99"],
            "yes" if result["per_core"][str(c)]["qualified"] else "no"))
    print("\nperformance index: %.2fx (the bar is %.2fx)" % (
        result["performance_index"], QUALIFY_RATIO))
    print("\n| Gate | Result |")
    print("|---|---|")
    for name, ok in result.get("gates", {}).items():
        print("| %s | %s |" % (name, "pass" if ok else "**fail**"))
    print("\nlocal qualification: %s" % ("PASS" if result["qualified"] else "FAIL"))


def run_all(args, cores, out, certs, data):
    """Run both images, the conformance suite and the slow-client check."""
    assert args and cores and out
    assert Path(certs).is_dir() and data.is_dir()
    candidate_image = "starter-candidate:" + str(os.getpid())
    result = {"machine": {"cpus": args.engine_cpus, "entities": args.entities},
              "settings": {"warmup": args.warmup, "duration": args.duration,
                           "connections": args.connections, "slow": args.slow},
              "baseline": {}, "candidate": {}}
    for c in cores:
        result["baseline"][str(c)] = bench_one(
            "baseline", "starter-baseline-nginx:h3", c, args, certs, data,
            SAMPLE / "models", out)
        result["candidate"][str(c)] = bench_one(
            "candidate", candidate_image, c, args, certs, data,
            SAMPLE / "models", out)
    perf = summarise(result["baseline"], result["candidate"], cores)
    result.update(perf)
    largest = max(cores)
    conf = conformance(candidate_image, largest, args, certs, data, SAMPLE / "models", out)
    slow = slow_compare(candidate_image, largest, args, certs, data, SAMPLE / "models", out)
    result["conformance"] = conf
    result["slow_client_ratio"] = round(slow, 4)
    result["gates"] = {
        "performance_all_cores": perf["qualified"],
        "conformance_must": not conf.get("must_fail"),
        "error_rate": all(v["error_rate"] <= SLO_ERROR_RATE for v in result["candidate"].values()),
        "legacy_refused": all(v["legacy_accepted"] == 0 for v in result["candidate"].values()),
        "slow_clients": slow >= 0.9,
    }
    result["qualified"] = all(result["gates"].values())
    (out / "qualification.json").write_text(json.dumps(result, indent=2) + "\n")
    print_report(result, cores)
    print("raw results in %s" % out)
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--binary", default="build/server", help="static linux/amd64 binary")
    ap.add_argument("--cores", default="1,2,4", help="comma-separated core counts")
    ap.add_argument("--entities", type=int, default=200_000,
                    help="entity store size (the official store is 3.5-5 million)")
    ap.add_argument("--warmup", type=int, default=15)
    ap.add_argument("--duration", type=int, default=45)
    ap.add_argument("--connections", type=int, default=256)
    ap.add_argument("--slow", type=int, default=64)
    ap.add_argument("--slow-check-s", type=int, default=10,
                    help="duration of each side of the slow-client comparison")
    ap.add_argument("--legacy-per-sec", type=int, default=20)
    ap.add_argument("--memory", default="4g")
    ap.add_argument("--port", type=int, default=18443)
    ap.add_argument("--capacity", action="store_true", help="also measure capacity")
    ap.add_argument("--cap-start", type=int, default=10)
    ap.add_argument("--cap-max", type=int, default=32768)
    ap.add_argument("--cap-step", type=int, default=12)
    ap.add_argument("--out", default="")
    ap.add_argument("--python", default=sys.executable,
                    help="Python with aioquic installed (for the conformance suite)")
    ap.add_argument("--loadgen", default=str(HERE / "loadgen" / "target" / "release" / "loadgen"))
    args = ap.parse_args()
    cores = [int(x) for x in args.cores.split(",") if x]
    assert cores and all(1 <= c <= 64 for c in cores)
    binary = Path(args.binary)
    assert str(binary)
    if not binary.is_absolute():
        binary = (Path.cwd() / binary).resolve()
    out = Path(args.out) if args.out else Path("results") / ("qualify-" + time.strftime("%Y%m%dT%H%M%SZ"))
    out.mkdir(parents=True, exist_ok=True)
    data = DEFAULT_DATA
    make_store(data, args.entities)
    certs = out / "certs"
    make_certs(certs)
    if not Path(args.loadgen).is_file():
        sh(["cargo", "build", "--release"], cwd=str(HERE / "loadgen"))
    args.engine_cpus = engine_cpus()
    build_baseline("starter-baseline-nginx:h3")
    build_candidate(binary, "starter-candidate:" + str(os.getpid()))
    result = run_all(args, cores, out, certs, data)
    return 0 if result["qualified"] else 1


if __name__ == "__main__":
    sys.exit((main)())
