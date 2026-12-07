#!/usr/bin/env python3
"""Reference semantics for Phase 1: validation, routing, stub output, entity
lookup, sink lines and error bodies.

This module is the executable definition of sections 4.2 to 4.4, 4.8 and 4.9
of the Phase 1 problem statement. The organiser harness uses the same code to
compute the expected response and sink lines for every request.

Usage as a tool:
    reference.py MANIFEST.json STORE < requests.jsonl > expected.jsonl
where each input line is {"body": "<raw request body>", "content_type": "..."}
and each output line is {"status", "response", "sinks": [[sink, line], ...]}.
"""
import json
import math
import re
import struct
import sys
from json.decoder import scanstring

# Exact error strings. Responses must use these byte for byte.
ERR_MALFORMED = "malformed JSON body"
ERR_ROUTING = "invalid routing fields"
ERR_FEATURES = "features must be an object"
ERR_FEATURE_VALUE = "invalid feature value"
ERR_CONTENT_TYPE = "unsupported content type"
ERR_MODEL = "model not found"
ERR_ENTITY = "entity not found"
ERR_NOT_FOUND = "not found"
ERR_TOO_LARGE = "payload too large"

BODY_BYTES_MAX = 64 * 1024
ROUTING_KEYS = ("request_id", "model_family", "model_version", "entity_id")
ENTITY_ID_RE = re.compile(r"[0-9a-f]{16}\Z")
SINK_FILES = 4

# Entity store layout (section 4.8). All integers little-endian.
STORE_MAGIC = b"P1STORE1"
STORE_HEADER_BYTES = 4096
INDEX_ENTRY_BYTES = 16      # u64 key, u64 absolute record offset
RECORD_HEAD_BYTES = 16      # u64 key, u32 count, u32 zero; then count x f32


class Manifest:
    """Routing table and sink rules from manifest.json."""

    def __init__(self, data):
        self.routes = {(m["model_family"], m["model_version"]) for m in data["models"]}
        self.sinks = [(r["feature"], float(r["min"]), float(r["max"]), int(r["sink"]))
                      for r in data.get("sinks", [])]
        for _, lo, hi, sink in self.sinks:
            assert lo < hi and 0 <= sink < SINK_FILES, "bad sink rule"

    def __contains__(self, route):
        return route in self.routes


def load_manifest(path):
    with open(path, "rb") as fh:
        return Manifest(json.load(fh))


class Store:
    """Reads the entity store with plain positional reads (no caching)."""

    def __init__(self, path):
        self.fh = open(path, "rb")
        head = self.fh.read(STORE_HEADER_BYTES)
        if head[:8] != STORE_MAGIC:
            raise ValueError("not an entity store: %s" % path)
        self.count, self.index_off, self.records_off, self.size = struct.unpack_from("<4Q", head, 8)

    def _read(self, off, n):
        self.fh.seek(off)
        data = self.fh.read(n)
        if len(data) != n:
            raise ValueError("entity store truncated")
        return data

    def index_entry(self, slot):
        return struct.unpack("<2Q", self._read(self.index_off + slot * INDEX_ENTRY_BYTES, INDEX_ENTRY_BYTES))

    def score(self, key):
        """Sum of the entity's values in double precision, or None if absent."""
        lo, hi = 0, self.count
        while lo < hi:
            mid = (lo + hi) // 2
            k, off = self.index_entry(mid)
            if k == key:
                rkey, count, _ = struct.unpack("<QII", self._read(off, RECORD_HEAD_BYTES))
                if rkey != key:
                    raise ValueError("entity store record does not match its index")
                vals = struct.unpack("<%df" % count, self._read(off + RECORD_HEAD_BYTES, 4 * count))
                return math.fsum(vals)
            if k < key:
                lo = mid + 1
            else:
                hi = mid
        return None


def _reject_constants(name):
    raise ValueError("non-standard JSON constant " + name)


def stub_output(features):
    """Sum of numeric values plus UTF-8 byte length of string values."""
    total = 0.0
    for value in features.values():
        if isinstance(value, bool) or value is None:
            continue
        if isinstance(value, (int, float)):
            total += float(value)
        elif isinstance(value, str):
            total += len(value.encode("utf-8"))
    return total


def content_type_ok(content_type):
    if content_type is None:
        return True
    media = content_type.split(";", 1)[0].strip().lower()
    return media == "application/json"


def validate(body_bytes, manifest, content_type="application/json"):
    """Everything up to and including routing. Returns (status, response, doc)."""
    if len(body_bytes) > BODY_BYTES_MAX:
        return 413, {"request_id": None, "error": ERR_TOO_LARGE}, None
    if not content_type_ok(content_type):
        return 400, {"request_id": None, "error": ERR_CONTENT_TYPE}, None
    try:
        doc = json.loads(body_bytes.decode("utf-8"), parse_constant=_reject_constants)
    except (ValueError, UnicodeDecodeError):
        return 400, {"request_id": None, "error": ERR_MALFORMED}, None
    if not isinstance(doc, dict):
        return 400, {"request_id": None, "error": ERR_MALFORMED}, None
    rid = doc.get("request_id") if isinstance(doc.get("request_id"), str) else None
    for key in ROUTING_KEYS:
        if not isinstance(doc.get(key), str):
            return 400, {"request_id": rid, "error": ERR_ROUTING}, None
    if not ENTITY_ID_RE.match(doc["entity_id"]):
        return 400, {"request_id": rid, "error": ERR_ROUTING}, None
    features = doc.get("features")
    if not isinstance(features, dict):
        return 400, {"request_id": rid, "error": ERR_FEATURES}, None
    for value in features.values():
        ok = value is None or isinstance(value, str) or \
            (isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value))
        if not ok:
            return 400, {"request_id": rid, "error": ERR_FEATURE_VALUE}, None
    if (doc["model_family"], doc["model_version"]) not in manifest:
        return 404, {"request_id": rid, "error": ERR_MODEL}, None
    return 200, {"request_id": rid, "model_family": doc["model_family"],
                 "model_version": doc["model_version"], "output": stub_output(features)}, doc


def expected(body_bytes, manifest, store, content_type="application/json"):
    """Return (status, response_dict) for one POST /v1/infer request.

    store is a Store, or None to skip the entity lookup (the response then has
    no entity_score; used when generating a corpus before the store exists).
    """
    status, resp, doc = validate(body_bytes, manifest, content_type)
    if status != 200 or store is None:
        return status, resp
    score = store.score(int(doc["entity_id"], 16))
    if score is None:
        return 404, {"request_id": resp["request_id"], "error": ERR_ENTITY}
    resp["entity_score"] = score
    return status, resp


# --- Sink lines (section 4.9) --------------------------------------------

_WS = re.compile(r"[ \t\n\r]*")


def _members(text, pos):
    """Yield (key, raw value text, value start) for the object starting at text[pos]."""
    dec = json.JSONDecoder(parse_constant=_reject_constants)
    pos = _WS.match(text, pos + 1).end()
    if text[pos] == "}":
        return
    while True:
        key, pos = scanstring(text, pos + 1)
        pos = _WS.match(text, pos).end() + 1          # skip ':'
        pos = _WS.match(text, pos).end()
        _, end = dec.raw_decode(text, pos)
        yield key, text[pos:end], pos
        pos = _WS.match(text, end).end()
        if text[pos] == "}":
            return
        pos = _WS.match(text, pos + 1).end()


def sink_lines(body_bytes, manifest):
    """The lines a successfully answered request appends, as [(sink, bytes)].

    One line per sink rule, in manifest order, whose feature is present with
    a JSON number value v and min <= v < max:
        <request_id as raw JSON string contents>\t<rule index>\t<value text>\n
    """
    text = body_bytes.decode("utf-8")
    top = {k: (raw, start) for k, raw, start in _members(text, _WS.match(text).end())}
    rid_raw = top["request_id"][0][1:-1]
    feats = {}
    for name, raw, _ in _members(text, top["features"][1]):
        feats[name] = raw
    out = []
    for i, (feature, lo, hi, sink) in enumerate(manifest.sinks):
        raw = feats.get(feature)
        if raw is None or raw[0] not in "-0123456789":
            continue
        if lo <= float(raw) < hi:
            out.append((sink, ("%s\t%d\t%s\n" % (rid_raw, i, raw)).encode("utf-8")))
    return out


def close_enough(got, want):
    diff = abs(got - want)
    return diff <= 1e-4 or diff <= 1e-3 * abs(want)


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    manifest = load_manifest(sys.argv[1])
    store = Store(sys.argv[2])
    for line in sys.stdin:
        item = json.loads(line)
        body = item["body"].encode("utf-8")
        status, resp = expected(body, manifest, store, item.get("content_type", "application/json"))
        sinks = [[s, l.decode()] for s, l in sink_lines(body, manifest)] if status == 200 else []
        print(json.dumps({"status": status, "response": resp, "sinks": sinks}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
