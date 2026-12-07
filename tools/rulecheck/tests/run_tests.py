#!/usr/bin/env python3
"""Run rulecheck over every fixture and compare with its expect.json.

Each fixture directory holds a small project and an expect.json with:
  result        "PASSED" or "FAILED"
  must_include  check IDs that must appear among the findings
  status        optional map of rule ID to expected status (e.g. EXEMPT)
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOL = HERE.parent / "rulecheck.py"


def run(fixture):
    expect = json.loads((fixture / "expect.json").read_text())
    with tempfile.NamedTemporaryFile(suffix=".json") as out:
        res = subprocess.run([sys.executable, str(TOOL), str(fixture), "--json", out.name],
                             capture_output=True, text=True)
        if res.returncode == 2:
            return ["tool error: " + res.stdout.strip()[-300:]]
        data = json.loads(Path(out.name).read_text())
    problems = []
    got = "FAILED" if res.returncode == 1 else "PASSED"
    if got != expect["result"]:
        problems.append("expected %s, got %s" % (expect["result"], got))
        if got == "FAILED":
            problems += ["  " + f["check"] + " " + f["file"] + ":" + str(f["line"]) + " " + f["message"]
                         for f in data["findings"]]
    checks = {f["check"] for f in data["findings"]}
    for c in expect.get("must_include", []):
        if c not in checks:
            problems.append("missing finding " + c)
    for rule, st in expect.get("status", {}).items():
        if data["status"].get(rule) != st:
            problems.append("%s expected %s, got %s" % (rule, st, data["status"].get(rule)))
    return problems


def main():
    failed = 0
    names = sys.argv[1:] or sorted(p.name for p in (HERE / "fixtures").iterdir() if p.is_dir())
    for name in names:
        problems = run(HERE / "fixtures" / name)
        print("%-16s %s" % (name, "ok" if not problems else "FAIL"))
        for p in problems:
            print("    " + p)
        failed += bool(problems)
    print("\n%d of %d fixtures failed" % (failed, len(names)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
