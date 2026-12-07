#!/usr/bin/env python3
"""Check a server's sink files after a load run (Phase 1 §4.9).

    sinkcheck.py --expect sinks.expect --dir SINK_DIR --counts c1.tsv [c2.tsv ... | DIR]

sinks.expect comes with the corpus: "<index>\\t<sink>\\t<line>" for every line
a correctly answered request writes. Each counts file comes from one load
generator run (loadgen --dump-counts): "<index>\\t<sent>\\t<answered correctly>".
A directory stands for every *.tsv file in it.

For every expected line, the number of copies found must be at least the
number of correct answers for that request and at most the number sent.
Lines that no request should have written and lines in the wrong file are
bad; a file whose last line has no newline is counted in "truncated". Prints a
JSON summary; exit status 1 on any error.
"""
import argparse
import json
import sys
from collections import Counter
from pathlib import Path

SINK_FILES = 4


def load_expect(path):
    """{line bytes: (corpus index, sink)}."""
    exp = {}
    with open(path, "rb") as fh:
        for raw in fh:
            idx, sink, line = raw.split(b"\t", 2)
            exp[line] = (int(idx), int(sink))
    return exp


def load_counts(paths):
    sent, ok = Counter(), Counter()
    files = []
    for p in paths:
        files += sorted(Path(p).glob("*.tsv")) if Path(p).is_dir() else [Path(p)]
    for p in files:
        for raw in Path(p).read_text().splitlines():
            idx, s, o = raw.split("\t")
            sent[int(idx)] += int(s)
            ok[int(idx)] += int(o)
    return sent, ok


def check(expect, sink_dir, sent, ok):
    found = Counter()
    bad = truncated = 0
    lines = 0
    sizes = {}
    for k in range(SINK_FILES):
        p = Path(sink_dir) / ("sink-%d.log" % k)
        data = p.read_bytes() if p.exists() else b""
        sizes["sink-%d.log" % k] = len(data)
        parts = data.split(b"\n")
        if parts[-1]:
            truncated += 1
        for line in parts[:-1]:
            lines += 1
            where = expect.get(line + b"\n")
            if where is None or where[1] != k:
                bad += 1
                continue
            found[line + b"\n"] += 1
    missing = excess = want = 0
    for line, (idx, _) in expect.items():
        c = found[line]
        want += ok[idx]
        missing += max(0, ok[idx] - c)
        excess += max(0, c - sent[idx])
    return {"lines": lines, "expected_at_least": want, "bad": bad, "missing": missing,
            "excess": excess, "truncated": truncated, "errors": bad + missing + excess + truncated,
            "bytes": sizes}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--expect", required=True)
    ap.add_argument("--dir", required=True)
    ap.add_argument("--counts", nargs="+", required=True)
    args = ap.parse_args()
    sent, ok = load_counts(args.counts)
    res = check(load_expect(args.expect), args.dir, sent, ok)
    print(json.dumps(res))
    return 1 if res["errors"] else 0


if __name__ == "__main__":
    sys.exit(main())
