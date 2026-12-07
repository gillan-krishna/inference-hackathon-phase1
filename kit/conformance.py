#!/usr/bin/env python3
"""Phase 1 conformance suite (HTTP/3 over QUIC v1, TLS 1.3 only).

Runs the functional checks of the Phase 1 problem statement against a live
server and prints PASS or FAIL per check. The organisers run this same file;
load, stability and slow-client checks (C9, C12, C13) are measured by the
benchmark harness instead.

Requires: pip install -r kit/requirements.txt   (aioquic)

Usage:
    conformance.py --host 127.0.0.1 --port 8443 --ca certs/ca.pem \\
                   --manifest kit/sample/models/manifest.json \\
                   --corpus kit/sample/corpus.jsonl \\
                   --store DATA_DIR/entities.store --sinks SINK_DIR [--json results.json]

--store is the entity store the server was started with (read-only here) and
--sinks the server's SINK_DIR, which the suite reads to check sink lines.
"""
import argparse
import asyncio
import json
import os
import random
import socket
import ssl
import sys
from pathlib import Path

from aioquic.asyncio.client import connect
from aioquic.asyncio.protocol import QuicConnectionProtocol
from aioquic.h3.connection import H3_ALPN, H3Connection
from aioquic.h3.events import DataReceived, HeadersReceived
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.events import ConnectionTerminated, StreamReset

sys.path.insert(0, str(Path(__file__).resolve().parent))
import reference as ref  # noqa: E402

TIMEOUT_S = 10.0
SNI = "bench.local"
# A key present in the store; set from --store before the checks run.
ENTITY = "0" * 16


class H3Client(QuicConnectionProtocol):
    """Minimal HTTP/3 client: one future per request stream."""

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.h3 = H3Connection(self._quic)
        self.waiting = {}
        self.closed = asyncio.get_event_loop().create_future()

    def quic_event_received(self, event):
        if isinstance(event, ConnectionTerminated):
            for fut, _ in self.waiting.values():
                if not fut.done():
                    fut.set_exception(ConnectionError("connection closed: %s" % event.reason_phrase))
            if not self.closed.done():
                self.closed.set_result(event)
            return
        if isinstance(event, StreamReset) and event.stream_id in self.waiting:
            fut, _ = self.waiting.pop(event.stream_id)
            if not fut.done():
                fut.set_exception(ConnectionResetError("stream reset, code %d" % event.error_code))
            return
        for h3_event in self.h3.handle_event(event):
            entry = self.waiting.get(getattr(h3_event, "stream_id", None))
            if entry is None:
                continue
            fut, parts = entry
            if isinstance(h3_event, HeadersReceived):
                parts["headers"] = dict((k.decode(), v.decode()) for k, v in h3_event.headers)
            elif isinstance(h3_event, DataReceived):
                parts["body"] += h3_event.data
            if getattr(h3_event, "stream_ended", False):
                self.waiting.pop(h3_event.stream_id, None)
                if not fut.done():
                    fut.set_result(parts)

    async def request(self, method, path, body=b"", content_type="application/json",
                      chunks=1, grease=False):
        sid = self._quic.get_next_available_stream_id()
        headers = [(b":method", method.encode()), (b":scheme", b"https"),
                   (b":authority", SNI.encode()), (b":path", path.encode())]
        if body or method == "POST":
            if content_type is not None:
                headers.append((b"content-type", content_type.encode()))
            headers.append((b"content-length", str(len(body)).encode()))
        fut = asyncio.get_event_loop().create_future()
        self.waiting[sid] = (fut, {"headers": {}, "body": b""})
        self.h3.send_headers(sid, headers, end_stream=not body)
        if grease:
            self._quic.send_stream_data(sid, b"\x21\x00")      # Reserved frame type, empty.
        if body:
            step = max(1, -(-len(body) // chunks))
            for k in range(0, len(body), step):
                self.h3.send_data(sid, body[k:k + step], end_stream=k + step >= len(body))
                if chunks > 1:
                    self.transmit()
                    await asyncio.sleep(0)
        self.transmit()
        parts = await asyncio.wait_for(fut, TIMEOUT_S)
        return int(parts["headers"].get(":status", "0")), parts["headers"], parts["body"]


def quic_config(ca, alpn=None):
    cfg = QuicConfiguration(is_client=True, alpn_protocols=alpn or H3_ALPN,
                            server_name=SNI, max_datagram_frame_size=None)
    cfg.load_verify_locations(ca)
    cfg.idle_timeout = 30.0
    return cfg


def body_for(fam, ver, features, rid="conf-1", entity=None):
    return json.dumps({"request_id": rid, "model_family": fam, "model_version": ver,
                       "entity_id": entity or ENTITY, "features": features},
                      separators=(",", ":")).encode()


def check_response(status, body, raw, manifest, store, content_type="application/json"):
    """Compare a response with the reference. Returns an error string or None."""
    want_status, want = ref.expected(raw, manifest, store, content_type)
    if status != want_status:
        return "status %d, expected %d" % (status, want_status)
    try:
        got = json.loads(body)
    except ValueError:
        return "response body is not JSON"
    if want_status != 200:
        if got.get("error") != want["error"]:
            return "error %r, expected %r" % (got.get("error"), want["error"])
        return None
    for key in ("request_id", "model_family", "model_version"):
        if got.get(key) != want[key]:
            return "%s %r, expected %r" % (key, got.get(key), want[key])
    if not isinstance(got.get("output"), (int, float)) or \
            not ref.close_enough(float(got["output"]), want["output"]):
        return "output %r, expected %r" % (got.get("output"), want["output"])
    if not isinstance(got.get("entity_score"), (int, float)) or \
            not ref.close_enough(float(got["entity_score"]), want["entity_score"]):
        return "entity_score %r, expected %r" % (got.get("entity_score"), want["entity_score"])
    return None


class Suite:
    def __init__(self, host, port, ca, manifest, corpus, store, sinks):
        self.host, self.port, self.ca = host, port, ca
        self.manifest = manifest
        self.corpus = corpus
        self.store, self.sinks = store, sinks
        self.fam, self.ver = sorted(manifest.routes)[0]
        self.rng = random.Random(1)
        self.results = []

    def entity(self, present=True):
        """A key in the store, or one that is not."""
        key = self.store.index_entry(self.rng.randrange(self.store.count))[0]
        if not present:
            key = key ^ 1 if self.rng.random() < 0.5 else (self.store.count + 7) << 32
        return "%016x" % key

    def conn(self, alpn=None):
        return connect(self.host, self.port, configuration=quic_config(self.ca, alpn),
                       create_protocol=H3Client, wait_connected=True)

    async def record(self, cid, level, name, fn):
        try:
            err = await asyncio.wait_for(fn(), 300)
        except Exception as exc:  # A crash in a check is a failed check.
            err = "%s: %s" % (type(exc).__name__, exc)
        self.results.append({"id": cid, "level": level, "name": name,
                             "pass": err is None, "detail": err or ""})
        print("%-4s %-6s %-4s %s%s" % (cid, level, "PASS" if err is None else "FAIL", name,
                                       "" if err is None else "  -- " + err), flush=True)

    async def expect(self, raws, content_type="application/json", **kw):
        async with self.conn() as c:
            for raw in raws:
                status, _, body = await c.request("POST", "/v1/infer", raw, content_type, **kw)
                err = check_response(status, body, raw, self.manifest, self.store, content_type)
                if err:
                    return "%s (body %s...)" % (err, raw[:60])
        return None

    # -- MUST ---------------------------------------------------------------------
    async def c1(self):
        async with self.conn() as c:
            status, _, body = await c.request("GET", "/healthz")
        if status != 200:
            return "status %d" % status
        return None if json.loads(body) == {"status": "ok"} else 'body must be {"status":"ok"}'

    async def c2(self):
        if not self.corpus:
            return "no corpus given (--corpus)"
        raws = []
        for it in self.corpus[:1000]:
            raw = it["body"].encode()
            off = it.get("entity_off", -1)
            if off >= 0:
                key = self.entity(self.rng.random() < 0.9).encode()
                raw = raw[:off] + key + raw[off + 16:]
            raws.append(raw)
        return await self.expect(raws)

    async def c3(self):
        return await self.expect([body_for(self.fam, "v-does-not-exist", {"a": 1}),
                                  body_for("no-such-family", self.ver, {"a": 1})])

    async def c4(self):
        good = body_for(self.fam, self.ver, {"a": 1})
        return await self.expect([good[:-3], b"{", b"[]", b"\"text\"", b"{\"request_id\":}", b"nul"])

    async def c5(self):
        f, v, e = self.fam, self.ver, ENTITY
        cases = [{"model_family": f, "model_version": v, "entity_id": e, "features": {}},
                 {"request_id": "r", "model_version": v, "entity_id": e, "features": {}},
                 {"request_id": "r", "model_family": f, "entity_id": e, "features": {}},
                 {"request_id": "r", "model_family": f, "model_version": v, "features": {}},
                 {"request_id": "r", "model_family": f, "model_version": v, "entity_id": e},
                 {"request_id": 5, "model_family": f, "model_version": v, "entity_id": e, "features": {}},
                 {"request_id": "r", "model_family": None, "model_version": v, "entity_id": e, "features": {}},
                 {"request_id": "r", "model_family": f, "model_version": v, "entity_id": 7, "features": {}},
                 {"request_id": "r", "model_family": f, "model_version": v, "entity_id": e, "features": [1]},
                 {"request_id": "r", "model_family": f, "model_version": v, "entity_id": e, "features": "x"}]
        return await self.expect([json.dumps(x).encode() for x in cases])

    async def c6(self):
        f, v = self.fam, self.ver
        return await self.expect([body_for(f, v, {"a": True}), body_for(f, v, {"a": 1, "b": [1, 2]}),
                                  body_for(f, v, {"a": {"nested": 1}}), body_for(f, v, {"a": False, "b": None})])

    async def c7(self):
        async with self.conn() as c:
            for n in range(10_000):
                raw = body_for(self.fam, self.ver, {"n": n, "s": "ab"}, "ka-%d" % n)
                status, _, body = await c.request("POST", "/v1/infer", raw)
                err = check_response(status, body, raw, self.manifest, self.store)
                if err:
                    return "request %d: %s" % (n, err)
        return None

    async def c8(self):
        async def worker(k):
            async with self.conn() as c:
                for n in range(10):
                    raw = body_for(self.fam, self.ver, {"k": k, "n": n}, "cc-%d-%d" % (k, n))
                    status, _, body = await c.request("POST", "/v1/infer", raw)
                    err = check_response(status, body, raw, self.manifest, self.store)
                    if err:
                        return err
            return None
        errs = [e for e in await asyncio.gather(*(worker(k) for k in range(256)), return_exceptions=True) if e]
        return None if not errs else "%d of 256 connections failed: %s" % (len(errs), errs[0])

    async def c10(self):
        raws = []
        for target in (32 * 1024, 64 * 1024 - 64):
            feats, k = {}, 0
            while len(body_for(self.fam, self.ver, feats)) < target - 40:
                feats["f%05d" % k] = (k % 997) / 7.0 if k % 3 else "label%d" % k
                k += 1
            raws.append(body_for(self.fam, self.ver, feats))
        return await self.expect(raws)

    async def c11(self):
        async with self.conn() as c:
            raws = [body_for(self.fam, self.ver, {"i": i}, "par-%d" % i) for i in range(100)]
            outs = await asyncio.gather(*(c.request("POST", "/v1/infer", r) for r in raws))
        for raw, (status, _, body) in zip(raws, outs):
            err = check_response(status, body, raw, self.manifest, self.store)
            if err:
                return err
        return None

    async def c15(self):
        """Older protocol versions must be refused."""
        failures = []
        loop = asyncio.get_event_loop()
        for name, fn in (("HTTP/1.1 clear text over TCP", self.legacy_h1_clear),
                         ("TLS 1.2 over TCP", lambda: self.legacy_tls(ssl.TLSVersion.TLSv1_2, ["http/1.1"])),
                         ("TLS 1.3 + h2 over TCP", lambda: self.legacy_tls(ssl.TLSVersion.TLSv1_3, ["h2"])),
                         ("TLS 1.3 + http/1.1 over TCP",
                          lambda: self.legacy_tls(ssl.TLSVersion.TLSv1_3, ["http/1.1"]))):
            if await loop.run_in_executor(None, fn):
                failures.append(name)
        for old in (ssl.TLSVersion.TLSv1, ssl.TLSVersion.TLSv1_1):
            try:
                if await loop.run_in_executor(None, lambda: self.legacy_tls(old, ["http/1.1"])):
                    failures.append(str(old))
            except (ssl.SSLError, ValueError):
                pass                                  # Local OpenSSL cannot even offer it.
        try:
            async with self.conn(alpn=["h3-29"]) as c:
                await c.request("GET", "/healthz")
                failures.append("QUIC with ALPN h3-29")
        except Exception:
            pass
        reply = await loop.run_in_executor(None, lambda: self.quic_initial_reply(0xff00001d))
        if reply is not None and not (reply[0] & 0x80 and reply[1:5] == b"\0\0\0\0"):
            failures.append("QUIC draft-29 Initial answered without Version Negotiation")
        return None if not failures else "accepted: " + "; ".join(failures)

    def legacy_h1_clear(self):
        try:
            with socket.create_connection((self.host, self.port), timeout=2) as s:
                raw = body_for(self.fam, self.ver, {"a": 1})
                s.sendall(b"POST /v1/infer HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
                          b"Content-Length: %d\r\n\r\n%s" % (len(raw), raw))
                data = s.recv(16)
                return data.startswith(b"HTTP/1.") and data[9:10] == b"2"
        except OSError:
            return False

    def legacy_tls(self, version, alpn):
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
        if version < ssl.TLSVersion.TLSv1_2:
            ctx.set_ciphers("DEFAULT:@SECLEVEL=0")
        ctx.minimum_version = version
        ctx.maximum_version = version
        ctx.set_alpn_protocols(alpn)
        try:
            with socket.create_connection((self.host, self.port), timeout=2) as raw:
                with ctx.wrap_socket(raw, server_hostname=SNI):
                    return True
        except (OSError, ssl.SSLError):
            return False

    def quic_initial_reply(self, version):
        pkt = bytes([0xc3]) + version.to_bytes(4, "big") + b"\x08" + os.urandom(8) + b"\x08" + \
            os.urandom(8) + b"\x00"
        pkt += (0x4000 | (1200 - len(pkt) - 2)).to_bytes(2, "big")
        pkt += os.urandom(1200 - len(pkt))
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.settimeout(1.0)
            s.sendto(pkt, (self.host, self.port))
            try:
                return s.recv(1500)
            except socket.timeout:
                return None

    # -- SHOULD -------------------------------------------------------------------
    async def s1(self):
        conns = []
        try:
            for _ in range(1024):
                cm = self.conn()
                conns.append((cm, await cm.__aenter__()))
            return await self.expect([body_for(self.fam, self.ver, {"a": 2})])
        finally:
            for cm, _ in conns:
                await cm.__aexit__(None, None, None)

    async def s2(self):
        return await self.expect([body_for(self.fam, self.ver, {"a": 1.5, "b": "xyz" * 50})], chunks=40)

    async def s3(self):
        async with self.conn() as c:
            try:
                status, _, _ = await c.request("POST", "/v1/infer", b"{" + b" " * (1024 * 1024) + b"}")
                if status not in (400, 413):
                    return "status %d for a 1 MB body" % status
            except ConnectionResetError:
                pass                                  # Resetting the stream is acceptable.
            raw = body_for(self.fam, self.ver, {"a": 1})
            status, _, body = await c.request("POST", "/v1/infer", raw)
            return check_response(status, body, raw, self.manifest, self.store)

    async def s4(self):
        async with self.conn() as c:
            status, _, body = await c.request("GET", "/nope")
            if status != 404 or json.loads(body) != {"error": ref.ERR_NOT_FOUND}:
                return 'GET /nope must return 404 {"error":"not found"}'
            status, _, _ = await c.request("DELETE", "/v1/infer")
            if not 400 <= status < 500:
                return "DELETE /v1/infer returned %d" % status
            raw = body_for(self.fam, self.ver, {"a": 1})
            status, _, body = await c.request("POST", "/v1/infer", raw)
            return check_response(status, body, raw, self.manifest, self.store)

    async def s5(self):
        return await self.expect([body_for(self.fam, self.ver, {"a": 1})], "text/plain")

    async def s6(self):
        async with self.conn() as c:
            _, headers, _ = await c.request("POST", "/v1/infer", body_for(self.fam, self.ver, {"a": 1}))
        if "content-length" not in headers:
            return "missing content-length"
        if not headers.get("content-type", "").startswith("application/json"):
            return "content-type is %r" % headers.get("content-type")
        return None

    async def s7(self):
        prefix = '{"request_id":"num","model_family":"%s","model_version":"%s","entity_id":"%s","features":' % (
            self.fam, self.ver, ENTITY)
        cases = ['{"a":-0}', '{"a":1e3,"b":2.5E-2}', '{"a":1E+2}', '{"a":4294967296123}',
                 '{"a":0.000001}', '{"a":-123.456789,"b":7}', '{"a":1.0e0}']
        return await self.expect([(prefix + c + "}").encode() for c in cases])

    async def s8(self):
        fmt = '{"request_id":%s,"model_family":"%s","model_version":"%s","entity_id":"' + ENTITY + '","features":%s}'
        raws = [(fmt % ('"plain"', self.fam, self.ver, '{"s":"é₹日"}')).encode(),
                (fmt % ('"a\\"b\\\\c"', self.fam, self.ver, '{"s":"x"}')).encode(),
                (fmt % ('"\\u00e9-id"', self.fam, self.ver, '{"s":"\\u00e9"}')).encode()]
        err = await self.expect(raws)
        if err:
            return err
        async with self.conn() as c:
            _, _, body = await c.request("POST", "/v1/infer", raws[1])
        return None if b'"request_id":"a\\"b\\\\c"' in body.replace(b" ", b"") else \
            "request_id with escapes was not echoed byte for byte"

    async def s9(self):
        reply = await asyncio.get_event_loop().run_in_executor(
            None, lambda: self.quic_initial_reply(0x1a2a3a4a))
        if reply is None:
            return "no Version Negotiation packet for an unknown QUIC version"
        if not (reply[0] & 0x80 and reply[1:5] == b"\0\0\0\0"):
            return "reply is not a Version Negotiation packet"
        dcid_len = reply[5]
        scid_len = reply[6 + dcid_len]
        versions = reply[7 + dcid_len + scid_len:]
        listed = {int.from_bytes(versions[k:k + 4], "big") for k in range(0, len(versions) - 3, 4)}
        return None if 1 in listed else "Version Negotiation does not list QUIC v1"

    async def c16(self):
        f, v = self.fam, self.ver
        raws = [body_for(f, v, {"a": 1}, "ent-%d" % i, self.entity()) for i in range(20)]
        raws += [body_for(f, v, {"a": 1}, "abs-%d" % i, self.entity(False)) for i in range(10)]
        raws += [body_for(f, v, {"a": 1}, "bad-%d" % i, e) for i, e in
                 enumerate([ENTITY.upper().replace("0", "A"), ENTITY[:15], ENTITY + "0", "", "g" * 16])]
        raws.append(body_for(f, "v-does-not-exist", {"a": 1}, "order", self.entity(False)))
        return await self.expect(raws)

    def sink_data(self):
        return [(Path(self.sinks) / ("sink-%d.log" % k)).read_bytes()
                if (Path(self.sinks) / ("sink-%d.log" % k)).exists() else b"" for k in range(4)]

    def sink_body(self, rid, inside):
        """A routed request whose features hit every sink rule (inside) or none."""
        feats = {}
        for feature, lo, hi, _ in self.manifest.sinks:
            if inside:
                feats[feature] = lo + (hi - lo) * 0.5 if hi - lo < 1e12 else lo + 1.0
            else:
                feats[feature] = hi + abs(hi) + 1.0
        return body_for(self.fam, self.ver, feats, rid, self.entity())

    async def c17(self):
        if not self.sinks:
            return "no sink directory given (--sinks)"
        if not self.manifest.sinks:
            return "the manifest has no sink rules"

        async def one(c, rid, inside):
            raw = self.sink_body(rid, inside)
            status, _, body = await c.request("POST", "/v1/infer", raw)
            err = check_response(status, body, raw, self.manifest, self.store)
            if err:
                return err
            data = self.sink_data()       # Read at once: lines must already be there.
            for sink, line in ref.sink_lines(raw, self.manifest):
                if line not in data[sink]:
                    return "line for %s not in sink-%d.log when its response arrived" % (rid, sink)
            if not ref.sink_lines(raw, self.manifest) and any(("%s\t" % rid).encode() in d for d in data):
                return "%s wrote a sink line but matches no rule" % rid
            return None
        async with self.conn() as c:
            for i in range(20):
                err = await one(c, "sink-seq-%d" % i, i % 4 != 3)
                if err:
                    return err
            errs = await asyncio.gather(*(one(c, "sink-par-%d" % i, True) for i in range(100)))
        errs = [e for e in errs if e]
        return errs[0] if errs else None

    async def s10(self):
        return await self.expect([body_for(self.fam, self.ver, {"a": 3})], grease=True)

    async def run(self):
        checks = [
            ("C1", "MUST", "GET /healthz returns 200 {\"status\":\"ok\"}", self.c1),
            ("C2", "MUST", "valid requests return correct output (corpus)", self.c2),
            ("C3", "MUST", "unknown model returns 404 model not found", self.c3),
            ("C4", "MUST", "malformed JSON returns 400", self.c4),
            ("C5", "MUST", "bad routing fields or features return 400", self.c5),
            ("C6", "MUST", "boolean, array or object feature returns 400", self.c6),
            ("C7", "MUST", "10 000 requests on one QUIC connection", self.c7),
            ("C8", "MUST", "256 concurrent QUIC connections", self.c8),
            ("C10", "MUST", "32 KB and 64 KB payloads", self.c10),
            ("C11", "MUST", "100 concurrent request streams on one connection", self.c11),
            ("C15", "MUST", "older HTTP, TLS and QUIC versions are refused", self.c15),
            ("C16", "MUST", "entity lookups: entity_score, entity not found, bad entity_id", self.c16),
            ("C17", "MUST", "sink lines are in the right file when the response arrives", self.c17),
            ("S1", "SHOULD", "1 024 idle QUIC connections accepted", self.s1),
            ("S2", "SHOULD", "request body split across 40 DATA frames", self.s2),
            ("S3", "SHOULD", "1 MB body rejected cleanly, connection reusable", self.s3),
            ("S4", "SHOULD", "unknown path 404, bad method 4xx, connection reusable", self.s4),
            ("S5", "SHOULD", "content-type text/plain returns 400", self.s5),
            ("S6", "SHOULD", "content-length and JSON content-type on responses", self.s6),
            ("S7", "SHOULD", "number edge cases", self.s7),
            ("S8", "SHOULD", "UTF-8 strings and escaped request_id", self.s8),
            ("S9", "SHOULD", "Version Negotiation for unknown QUIC versions lists v1", self.s9),
            ("S10", "SHOULD", "reserved (grease) frames on a request stream are ignored", self.s10),
        ]
        for cid, level, name, fn in checks:
            await self.record(cid, level, name, fn)
        return self.results


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8443)
    ap.add_argument("--ca", required=True, help="CA certificate that signed the server certificate")
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--corpus", help="corpus.jsonl with valid and invalid requests")
    ap.add_argument("--store", required=True, help="the entity store the server reads (DATA_DIR/entities.store)")
    ap.add_argument("--sinks", help="the server's SINK_DIR, to check sink lines (C17)")
    ap.add_argument("--json", help="write results to this file")
    args = ap.parse_args()
    global ENTITY
    manifest = ref.load_manifest(args.manifest)
    store = ref.Store(args.store)
    ENTITY = "%016x" % store.index_entry(0)[0]
    corpus = [json.loads(l) for l in open(args.corpus)] if args.corpus else []
    results = asyncio.run(Suite(args.host, args.port, args.ca, manifest, corpus, store, args.sinks).run())
    must_fail = [r["id"] for r in results if r["level"] == "MUST" and not r["pass"]]
    should = [r for r in results if r["level"] == "SHOULD"]
    should_pass = sum(1 for r in should if r["pass"])
    print("\nMUST failures: %s" % (", ".join(must_fail) or "none"))
    print("SHOULD passed: %d of %d" % (should_pass, len(should)))
    if args.json:
        Path(args.json).write_text(json.dumps({"results": results, "must_fail": must_fail,
                                               "should_passed": should_pass}, indent=2))
    return 1 if must_fail else 0


if __name__ == "__main__":
    sys.exit(main())
