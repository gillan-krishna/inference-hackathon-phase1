// Phase 1 baseline: the full Phase 1 contract implemented in nginx + njs.
// Deliberately idiomatic rather than tuned, so it represents what a stock,
// widely deployed server achieves. Teams must beat it on throughput, p50 and
// p99 by at least 20% at 1, 2 and 4 cores to qualify.
//
// The handler keeps the store descriptor open, caches the store header and the
// index in memory, reuses its record buffers, keeps the sink descriptors open,
// and precompiles the per-feature sink regexes. It still uses synchronous I/O
// on the nginx event loop; it is a competent stock implementation, not a tuned
// one.
import fs from "fs";

const DATA_DIR = process.env.DATA_DIR || "/data";
const SINK_DIR = process.env.SINK_DIR || "/sinks";
const STORE = DATA_DIR + "/entities.store";
const ENTITY_RE = /^[0-9a-f]{16}$/;
const RID_RE = /"request_id"\s*:\s*"((?:[^"\\]|\\.)*)"/;
const VALUES_MAX = 4096;

const ROUTES = {};
for (let i = 0; i < manifest.models.length; i++) {
    const m = manifest.models[i];
    ROUTES[m.model_family + "\u0000" + m.model_version] = true;
}

function escapeRe(s) {
    return s.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

const SINK_RULES = [];
const sinkSpec = manifest.sinks || [];
for (let i = 0; i < sinkSpec.length; i++) {
    const rule = sinkSpec[i];
    SINK_RULES.push({
        feature: rule.feature,
        min: rule.min,
        max: rule.max,
        sink: rule.sink,
        re: new RegExp('"' + escapeRe(rule.feature) + '"\\s*:\\s*(-?[0-9][0-9eE.+-]*)'),
    });
}
const sinkFds = [null, null, null, null];

function readExact(fd, buf, len, pos) {
    let got = 0;
    while (got < len) {
        const n = fs.readSync(fd, buf, got, len - got, pos + got);
        if (n <= 0) {
            throw new Error("entity store truncated");
        }
        got += n;
    }
}

// One descriptor and one cached index for the whole worker.
const storeFd = fs.openSync(STORE, "r");
const storeHeader = Buffer.allocUnsafe(40);
readExact(storeFd, storeHeader, 40, 0);
const storeCount = storeHeader.readUInt32LE(8) + storeHeader.readUInt32LE(12) * 4294967296;
const indexOff = storeHeader.readUInt32LE(16) + storeHeader.readUInt32LE(20) * 4294967296;
const indexEntry = Buffer.allocUnsafe(16);
const recordHead = Buffer.allocUnsafe(16);
const recordValues = Buffer.allocUnsafe(4 * VALUES_MAX);

// Sum of the entity's values, or null when the key is not in the store.
function entityScore(id) {
    const hi = parseInt(id.slice(0, 8), 16);
    const lo = parseInt(id.slice(8), 16);
    let a = 0;
    let b = storeCount;
    while (a < b) {
        const mid = Math.floor((a + b) / 2);
        readExact(storeFd, indexEntry, 16, indexOff + mid * 16);
        const klo = indexEntry.readUInt32LE(0);
        const khi = indexEntry.readUInt32LE(4);
        if (khi === hi && klo === lo) {
            const off = indexEntry.readUInt32LE(8) +
                indexEntry.readUInt32LE(12) * 4294967296;
            readExact(storeFd, recordHead, 16, off);
            const count = recordHead.readUInt32LE(8);
            if (count > VALUES_MAX) {
                throw new Error("entity record too large");
            }
            readExact(storeFd, recordValues, 4 * count, off + 16);
            let sum = 0;
            for (let j = 0; j < count; j++) {
                sum += recordValues.readFloatLE(4 * j);
            }
            return sum;
        }
        if (khi < hi || (khi === hi && klo < lo)) {
            a = mid + 1;
        } else {
            b = mid;
        }
    }
    return null;
}

function writeAll(fd, text) {
    const buf = Buffer.from(text, "utf8");
    let off = 0;
    while (off < buf.length) {
        const n = fs.writeSync(fd, buf, off, buf.length - off);
        if (n <= 0) {
            throw new Error("sink write failed");
        }
        off += n;
    }
}

// Append this request's sink lines, grouped per sink file.
function writeSinks(text, features) {
    if (SINK_RULES.length === 0) {
        return;
    }
    const rid = RID_RE.exec(text);
    const lines = ["", "", "", ""];
    for (let i = 0; i < SINK_RULES.length; i++) {
        const rule = SINK_RULES[i];
        const v = features[rule.feature];
        if (typeof v !== "number" || !(v >= rule.min && v < rule.max)) {
            continue;
        }
        const m = rule.re.exec(text);
        if (m === null) {
            continue;
        }
        lines[rule.sink] += rid[1] + "\t" + i + "\t" + m[1] + "\n";
    }
    for (let k = 0; k < 4; k++) {
        if (lines[k] === "") {
            continue;
        }
        if (sinkFds[k] === null) {
            sinkFds[k] = fs.openSync(SINK_DIR + "/sink-" + k + ".log", "a");
        }
        writeAll(sinkFds[k], lines[k]);
    }
}

function reply(r, status, obj) {
    r.headersOut["Content-Type"] = "application/json";
    r.return(status, JSON.stringify(obj));
}

function infer(r) {
    if (r.method !== "POST") {
        return reply(r, 405, { request_id: null, error: "method not allowed" });
    }
    const ct = r.headersIn["Content-Type"];
    if (ct !== undefined && ct.split(";")[0].trim().toLowerCase() !== "application/json") {
        return reply(r, 400, { request_id: null, error: "unsupported content type" });
    }
    let doc;
    try {
        doc = JSON.parse(r.requestText);
    } catch (e) {
        return reply(r, 400, { request_id: null, error: "malformed JSON body" });
    }
    if (doc === null || typeof doc !== "object" || Array.isArray(doc)) {
        return reply(r, 400, { request_id: null, error: "malformed JSON body" });
    }
    const rid = typeof doc.request_id === "string" ? doc.request_id : null;
    if (typeof doc.request_id !== "string" || typeof doc.model_family !== "string" ||
        typeof doc.model_version !== "string" || typeof doc.entity_id !== "string" ||
        !ENTITY_RE.test(doc.entity_id)) {
        return reply(r, 400, { request_id: rid, error: "invalid routing fields" });
    }
    const f = doc.features;
    if (f === null || typeof f !== "object" || Array.isArray(f)) {
        return reply(r, 400, { request_id: rid, error: "features must be an object" });
    }
    let total = 0;
    for (const k in f) {
        const v = f[k];
        if (v === null) {
            continue;
        }
        if (typeof v === "number") {
            total += v;
        } else if (typeof v === "string") {
            total += Buffer.byteLength(v, "utf8");
        } else {
            return reply(r, 400, { request_id: rid, error: "invalid feature value" });
        }
    }
    if (ROUTES[doc.model_family + "\u0000" + doc.model_version] !== true) {
        return reply(r, 404, { request_id: rid, error: "model not found" });
    }
    const score = entityScore(doc.entity_id);
    if (score === null) {
        return reply(r, 404, { request_id: rid, error: "entity not found" });
    }
    writeSinks(r.requestText, f);
    return reply(r, 200, {
        request_id: rid, model_family: doc.model_family,
        model_version: doc.model_version, output: total, entity_score: score,
    });
}

export default { infer };
