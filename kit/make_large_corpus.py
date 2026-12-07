#!/usr/bin/env python3
"""Make a large-body copy of the public sample corpus.

Some requests are padded to almost the 64 KiB body limit by lengthening their
`request_id`. The body stays valid, the features and expected outputs are
unchanged, and only requests that write no sink lines are chosen so that
`sinks.expect` still matches.

    make_large_corpus.py kit/sample [--target-bytes 60000] [--rate 0.25]

Writes `corpus-large.jsonl` and `corpus-large.bin` next to the sample.
"""
import argparse
import json
from pathlib import Path

BODY_BYTES_MAX = 64 * 1024
ENTITY_MARKER = b'"entity_id":"'


def inflate(body, target):
    """Return (new_body, new_request_id) with the body padded to target bytes."""
    assert isinstance(body, str)
    assert target > 0
    doc = json.loads(body)
    rid = doc.get("request_id")
    if not isinstance(rid, str):
        return body, rid
    delta = target - len(body.encode("utf-8"))
    if delta <= 0:
        return body, rid
    new_rid = rid + ("a" * delta)
    old = '"request_id":"%s"' % rid
    new = '"request_id":"%s"' % new_rid
    if old not in body:
        return body, rid
    new_body = body.replace(old, new, 1)
    if len(new_body.encode("utf-8")) > BODY_BYTES_MAX:
        return body, rid
    return new_body, new_rid


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("sample_dir")
    ap.add_argument("--target-bytes", type=int, default=60000)
    ap.add_argument("--rate", type=float, default=0.25)
    args = ap.parse_args()
    assert args.target_bytes > 0
    assert args.rate >= 0
    if args.target_bytes > BODY_BYTES_MAX:
        raise SystemExit("--target-bytes must be at most %d" % BODY_BYTES_MAX)

    src = Path(args.sample_dir)
    records = [json.loads(line) for line in
               (src / "corpus.jsonl").read_text().splitlines() if line.strip()]
    eligible = [n for n, r in enumerate(records)
                if r.get("status") == 200 and not r.get("sinks")]
    want = max(1, int(len(records) * args.rate))
    step = max(1, len(eligible) // want) if eligible else 1
    chosen = set(eligible[::step][:want])

    large = 0
    with (src / "corpus-large.jsonl").open("w") as js, \
            (src / "corpus-large.bin").open("wb") as bn:
        for n, rec in enumerate(records):
            body = rec["body"]
            status = rec["status"]
            output = rec["output"]
            rid = None
            if n in chosen:
                body, rid = inflate(body, args.target_bytes)
                if len(body) > len(rec["body"]):
                    large += 1
            if status == 200 and not isinstance(rid, str):
                rid = json.loads(body).get("request_id")
            raw = body.encode("utf-8")
            at = raw.find(ENTITY_MARKER)
            entity_off = at + len(ENTITY_MARKER) if at >= 0 else -1
            rec["body"] = body
            rec["entity_off"] = entity_off
            js.write(json.dumps(rec) + "\n")
            out_txt = "-" if output is None else repr(float(output))
            rid_txt = rid if status == 200 and isinstance(rid, str) else "-"
            bn.write(("%d\t%s\t%s\t%d\t%s\n" % (
                status, out_txt, rid_txt, len(raw), entity_off)).encode())
            bn.write(raw + b"\n")

    print(json.dumps({"records": len(records), "large": large,
                      "target_bytes": args.target_bytes}))


if __name__ == "__main__":
    entry = globals()["main"]
    entry()
