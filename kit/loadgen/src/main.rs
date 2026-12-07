//! loadgen: HTTP/3 load generator for the hackathon benchmark harness.
//!
//! Modes:
//!   closed    N QUIC connections, each sends its next request as soon as the
//!             previous response arrives (closed loop, one stream at a time).
//!   capacity  N simulated users with a random think time between requests.
//!   probe     One GET (default /healthz); prints status and body.
//!
//! Extras, usable with closed and capacity:
//!   --slow N             QUIC connections that open a request stream and
//!                        trickle its body forever (slow clients).
//!   --legacy-per-sec R   Interleave R connection attempts per second that use
//!                        older protocol versions. Each one must be refused:
//!                          h1-clear      HTTP/1.1 in clear text over TCP
//!                          tls12-tcp     TLS 1.2 handshake over TCP
//!                          tls13-tcp-h2  TLS 1.3 + ALPN h2 over TCP
//!                          tls13-tcp-h1  TLS 1.3 + ALPN http/1.1 over TCP
//!                          quic-h3-29    QUIC v1 with ALPN h3-29 (draft HTTP/3)
//!                          quic-draft29  QUIC version 0xff00001d Initial packet
//!                        Any attempt the server accepts counts as a failed request.
//!   --dump-responses F   Write the last response per corpus index seen while
//!                        measuring (index, status, body hex, entity) to F.
//!   --entities F         The session's entity key file (count x {u64 key, f64
//!                        score}). Each request's placeholder entity_id is
//!                        replaced by a drawn key; absent keys expect 404.
//!   --entity-mix P,H,A   Draw from a hot set of H entities with probability P,
//!                        an absent key with probability A, otherwise any entity.
//!   --entity-seed N      Seed of the hot set (the same for every run of a session).
//!   --dump-counts F      Per corpus index, the number of requests sent with an
//!                        existing entity that expect 200, and the number answered
//!                        correctly, over the whole run including warm-up
//!                        ("index\tsent\tok"); the input of the sink check.
//!
//! Every response is verified against the corpus: status, echoed request_id and
//! numeric output within tolerance. Latency is measured from opening the request
//! stream to the end of the response body, in microseconds.
//!
//! Corpus format (written by gen_corpus.py, *.bin):
//!   repeated: "<status>\t<output|->\t<request_id|->\t<body_len>\t<entity_off|->\n" <body> "\n"
//! entity_off is the byte offset of the 16-hex-digit entity_id placeholder.

use bytes::{Buf, Bytes};
use std::env;
use std::fs;
use std::io::{Read, Write};
use std::net::{SocketAddr, TcpStream, ToSocketAddrs, UdpSocket};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::collections::HashMap;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

type BoxError = Box<dyn std::error::Error + Send + Sync>;
type Sender = h3::client::SendRequest<h3_quinn::OpenStreams, Bytes>;

static DEBUG_LEFT: std::sync::atomic::AtomicI64 = std::sync::atomic::AtomicI64::new(5);
const SUB_BUCKETS: usize = 64;
const BUCKETS: usize = 40 * SUB_BUCKETS;
const LEGACY_KINDS: [&str; 6] =
    ["h1-clear", "tls12-tcp", "tls13-tcp-h2", "tls13-tcp-h1", "quic-h3-29", "quic-draft29"];

/// Log-linear latency histogram in microseconds, about 1.5% resolution.
#[derive(Clone)]
struct Histogram {
    counts: Vec<u64>,
    total: u64,
    max_us: u64,
}

impl Histogram {
    fn new() -> Self {
        Histogram { counts: vec![0; BUCKETS], total: 0, max_us: 0 }
    }
    fn index(us: u64) -> usize {
        if us < SUB_BUCKETS as u64 {
            return us as usize;
        }
        let msb = 63 - us.leading_zeros() as usize;
        let shift = msb - 6;
        let sub = ((us >> shift) as usize) & (SUB_BUCKETS - 1);
        ((shift + 1) * SUB_BUCKETS + sub).min(BUCKETS - 1)
    }
    fn value(idx: usize) -> u64 {
        if idx < SUB_BUCKETS {
            return idx as u64;
        }
        let shift = idx / SUB_BUCKETS - 1;
        ((SUB_BUCKETS as u64) | (idx % SUB_BUCKETS) as u64) << shift
    }
    fn record(&mut self, us: u64) {
        self.counts[Self::index(us)] += 1;
        self.total += 1;
        self.max_us = self.max_us.max(us);
    }
    fn merge(&mut self, o: &Histogram) {
        for (a, b) in self.counts.iter_mut().zip(o.counts.iter()) {
            *a += *b;
        }
        self.total += o.total;
        self.max_us = self.max_us.max(o.max_us);
    }
    fn percentile(&self, p: f64) -> u64 {
        if self.total == 0 {
            return 0;
        }
        let target = ((self.total as f64) * p / 100.0).ceil().max(1.0) as u64;
        let mut seen = 0;
        for (idx, c) in self.counts.iter().enumerate() {
            seen += c;
            if seen >= target {
                return Self::value(idx);
            }
        }
        self.max_us
    }
}

struct Request {
    status: u16,
    output: Option<Vec<f64>>,
    request_id: Option<String>,
    body: Bytes,
    entity_off: Option<usize>,
}

/// The entity store as the load generator sees it: keys and expected scores.
struct Entities {
    keys: Vec<(u64, f64)>,
    hot: Vec<u32>,
    hot_p: f64,
    absent_p: f64,
}

/// What one request was sent with.
#[derive(Clone, Copy)]
enum Pick {
    None,
    Present(u32),
    Absent,
}

#[derive(Default)]
struct Counters {
    ok: u64,
    status_mismatch: u64,
    output_mismatch: u64,
    conn_errors: u64,
    timeouts: u64,
}

struct Shared {
    hist: Mutex<Histogram>,
    counters: Mutex<Counters>,
    legacy: Mutex<[(u64, u64); 6]>,
    measuring: AtomicBool,
    stop: AtomicBool,
    slow_reconnects: AtomicU64,
    graceful_closes: AtomicU64,
    /// Last response seen per corpus index (only with --dump-responses).
    dump: Mutex<HashMap<usize, (u16, Vec<u8>, Pick)>>,
    /// Per corpus index: requests sent that should write sink lines, and how
    /// many of them were answered correctly (only with --dump-counts).
    sent: Vec<AtomicU64>,
    okc: Vec<AtomicU64>,
}

#[derive(Clone)]
struct Config {
    target: SocketAddr,
    sni: String,
    ca: String,
    mode: String,
    path: String,
    connections: usize,
    warmup: Duration,
    duration: Duration,
    think_ms_min: u64,
    think_ms_max: u64,
    slow: usize,
    legacy_per_sec: u64,
    timeout: Duration,
    corpus: String,
    seed: u64,
    threads: usize,
    dump_responses: String,
    entities: String,
    entity_mix: (f64, usize, f64),
    entity_seed: u64,
    dump_counts: String,
}

fn parse_args() -> Config {
    let mut cfg = Config {
        target: "127.0.0.1:8443".parse().unwrap(),
        sni: "bench.local".into(),
        ca: String::new(),
        mode: "closed".into(),
        path: "/healthz".into(),
        connections: 256,
        warmup: Duration::from_secs(10),
        duration: Duration::from_secs(30),
        think_ms_min: 50,
        think_ms_max: 150,
        slow: 0,
        legacy_per_sec: 0,
        timeout: Duration::from_secs(5),
        corpus: String::new(),
        seed: 1,
        threads: std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4),
        dump_responses: String::new(),
        entities: String::new(),
        entity_mix: (0.0, 0, 0.0),
        entity_seed: 1,
        dump_counts: String::new(),
    };
    let args: Vec<String> = env::args().skip(1).collect();
    let mut i = 0;
    while i < args.len() {
        let v = args.get(i + 1).cloned().unwrap_or_default();
        match args[i].as_str() {
            "--target" => cfg.target = v.to_socket_addrs().expect("target").next().expect("target"),
            "--sni" => cfg.sni = v,
            "--ca" => cfg.ca = v,
            "--mode" => cfg.mode = v,
            "--path" => cfg.path = v,
            "--connections" | "--users" => cfg.connections = v.parse().expect("connections"),
            "--warmup" => cfg.warmup = Duration::from_secs(v.parse().expect("warmup")),
            "--duration" => cfg.duration = Duration::from_secs(v.parse().expect("duration")),
            "--think-ms" => {
                let (a, b) = v.split_once('-').expect("think-ms like 50-150");
                cfg.think_ms_min = a.parse().expect("think");
                cfg.think_ms_max = b.parse().expect("think");
            }
            "--slow" => cfg.slow = v.parse().expect("slow"),
            "--legacy-per-sec" => cfg.legacy_per_sec = v.parse().expect("legacy"),
            "--timeout" => cfg.timeout = Duration::from_secs(v.parse().expect("timeout")),
            "--corpus" => cfg.corpus = v,
            "--seed" => cfg.seed = v.parse().expect("seed"),
            "--threads" => cfg.threads = v.parse().expect("threads"),
            "--dump-responses" => cfg.dump_responses = v,
            "--entities" => cfg.entities = v,
            "--entity-mix" => {
                let p: Vec<&str> = v.split(',').collect();
                assert_eq!(p.len(), 3, "--entity-mix P,H,A");
                cfg.entity_mix = (p[0].parse().expect("P"), p[1].parse().expect("H"), p[2].parse().expect("A"));
            }
            "--entity-seed" => cfg.entity_seed = v.parse().expect("entity-seed"),
            "--dump-counts" => cfg.dump_counts = v,
            "-h" | "--help" => {
                eprintln!(
                    "usage: loadgen --ca CA.pem [--target host:port] [--sni name]\n\
                     \t[--mode closed|capacity|probe] [--corpus FILE.bin] [--connections N | --users N]\n\
                     \t[--warmup S] [--duration S] [--think-ms MIN-MAX] [--slow N]\n\
                     \t[--legacy-per-sec R] [--timeout S] [--seed N] [--threads N] [--path /healthz]\n\
                     \t[--dump-responses FILE] [--entities FILE --entity-mix P,H,A --entity-seed N]\n\
                     \t[--dump-counts FILE]"
                );
                std::process::exit(0);
            }
            other => panic!("unknown argument {other}"),
        }
        i += 2;
    }
    assert!(!cfg.ca.is_empty(), "--ca is required");
    assert!(cfg.mode == "probe" || !cfg.corpus.is_empty(), "--corpus is required");
    cfg
}

fn load_corpus(path: &str) -> Vec<Request> {
    let data = fs::read(path).expect("read corpus");
    let mut out = Vec::new();
    let mut pos = 0;
    while pos < data.len() {
        let nl = data[pos..].iter().position(|&c| c == b'\n').expect("header") + pos;
        let header = std::str::from_utf8(&data[pos..nl]).expect("utf8 header");
        let parts: Vec<&str> = header.split('\t').collect();
        assert!(parts.len() == 4 || parts.len() == 5, "bad corpus header: {header}");
        let len: usize = parts[3].parse().expect("len");
        let body = Bytes::copy_from_slice(&data[nl + 1..nl + 1 + len]);
        pos = nl + 1 + len + 1;
        let output = if parts[1] == "-" {
            None
        } else {
            Some(parts[1].split(',').map(|x| x.parse::<f64>().expect("output")).collect())
        };
        let request_id = if parts[2] == "-" { None } else { Some(parts[2].to_string()) };
        let entity_off = match parts.get(4) {
            Some(&"-") | None => None,
            Some(o) => Some(o.parse::<usize>().expect("entity_off")),
        };
        if let Some(o) = entity_off {
            assert!(o + 16 <= body.len(), "entity_off out of range");
        }
        out.push(Request { status: parts[0].parse().expect("status"), output, request_id, body, entity_off });
    }
    assert!(!out.is_empty(), "empty corpus");
    out
}

fn load_entities(cfg: &Config) -> Option<Entities> {
    if cfg.entities.is_empty() {
        return None;
    }
    let data = fs::read(&cfg.entities).expect("read entities");
    assert!(!data.is_empty() && data.len() % 16 == 0, "bad entity key file");
    let keys: Vec<(u64, f64)> = data
        .chunks_exact(16)
        .map(|c| (u64::from_le_bytes(c[..8].try_into().unwrap()), f64::from_le_bytes(c[8..].try_into().unwrap())))
        .collect();
    let (hot_p, hot_n, absent_p) = cfg.entity_mix;
    let mut rng = Rng(cfg.entity_seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1);
    let hot = (0..hot_n.min(keys.len())).map(|_| (rng.next() % keys.len() as u64) as u32).collect();
    Some(Entities { keys, hot, hot_p, absent_p })
}

impl Entities {
    fn pick(&self, rng: &mut Rng) -> Pick {
        let r = (rng.next() >> 11) as f64 / (1u64 << 53) as f64;
        if r < self.absent_p {
            return Pick::Absent;
        }
        if r < self.absent_p + self.hot_p && !self.hot.is_empty() {
            return Pick::Present(self.hot[(rng.next() % self.hot.len() as u64) as usize]);
        }
        Pick::Present((rng.next() % self.keys.len() as u64) as u32)
    }

    /// The 16 hex digits to put in the body for this pick.
    fn key_hex(&self, pick: Pick, rng: &mut Rng) -> [u8; 16] {
        let key = match pick {
            Pick::Present(i) => self.keys[i as usize].0,
            // Next to an existing key (flip its low bit), or past the last one.
            _ if rng.next() % 2 == 0 => self.keys[(rng.next() % self.keys.len() as u64) as usize].0 ^ 1,
            _ => ((self.keys.len() as u64 + rng.next() % 1_000_000) << 32) | (rng.next() & 0xffff_ffff),
        };
        let mut out = [0u8; 16];
        let hex = b"0123456789abcdef";
        for (k, o) in out.iter_mut().enumerate() {
            *o = hex[((key >> (60 - 4 * k)) & 0xf) as usize];
        }
        out
    }
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.0 = x;
        x
    }
}

// ---------------------------------------------------------------------------
// TLS and QUIC setup.
// ---------------------------------------------------------------------------

fn root_store(ca: &str) -> rustls::RootCertStore {
    let mut roots = rustls::RootCertStore::empty();
    let pem = fs::read(ca).expect("read CA");
    for cert in rustls_pemfile::certs(&mut &pem[..]) {
        roots.add(cert.expect("CA cert")).expect("add CA");
    }
    roots
}

fn quic_client_config(cfg: &Config, alpn: &[u8]) -> quinn::ClientConfig {
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    let mut tls = rustls::ClientConfig::builder_with_provider(provider)
        .with_protocol_versions(&[&rustls::version::TLS13])
        .expect("tls13")
        .with_root_certificates(root_store(&cfg.ca))
        .with_no_client_auth();
    tls.alpn_protocols = vec![alpn.to_vec()];
    let qc = quinn::crypto::rustls::QuicClientConfig::try_from(tls).expect("quic tls");
    let mut client = quinn::ClientConfig::new(Arc::new(qc));
    let mut transport = quinn::TransportConfig::default();
    transport.max_idle_timeout(Some(Duration::from_secs(30).try_into().unwrap()));
    transport.keep_alive_interval(Some(Duration::from_secs(10)));
    client.transport_config(Arc::new(transport));
    client
}

fn endpoint(client: &quinn::ClientConfig) -> quinn::Endpoint {
    let mut ep = quinn::Endpoint::client("0.0.0.0:0".parse().unwrap()).expect("endpoint");
    ep.set_default_client_config(client.clone());
    ep
}

async fn h3_connect(ep: &quinn::Endpoint, cfg: &Config) -> Result<Sender, BoxError> {
    let conn = tokio::time::timeout(cfg.timeout, ep.connect(cfg.target, &cfg.sni)?).await??;
    // Grease frames are valid HTTP/3, but some servers (nginx 1.27 among them)
    // abort request bodies that contain them. The benchmark measures servers,
    // not their tolerance of grease, so the load generator does not send any.
    let (mut driver, sender) = h3::client::builder()
        .send_grease(false)
        .build(h3_quinn::Connection::new(conn))
        .await?;
    tokio::spawn(async move {
        let _ = driver.wait_idle().await;
    });
    Ok(sender)
}

struct Response {
    status: u16,
    body: Vec<u8>,
}

async fn h3_request(send: &mut Sender, cfg: &Config, method: http::Method, path: &str, body: Bytes)
    -> Result<Response, BoxError> {
    let mut b = http::Request::builder().method(method).uri(format!("https://{}{}", cfg.sni, path));
    if !body.is_empty() {
        b = b.header("content-type", "application/json").header("content-length", body.len());
    }
    let mut s = send.send_request(b.body(())?).await?;
    if !body.is_empty() {
        s.send_data(body).await?;
    }
    s.finish().await?;
    let resp = s.recv_response().await?;
    let mut out = Vec::new();
    while let Some(mut chunk) = s.recv_data().await? {
        while chunk.has_remaining() {
            let c = chunk.chunk();
            let n = c.len();
            out.extend_from_slice(c);
            chunk.advance(n);
        }
    }
    Ok(Response { status: resp.status().as_u16(), body: out })
}

// ---------------------------------------------------------------------------
// Verification.
// ---------------------------------------------------------------------------

fn parse_output(body: &[u8]) -> Option<Vec<f64>> {
    let text = std::str::from_utf8(body).ok()?;
    let at = text.find("\"output\"")? + 8;
    let rest = text[at..].trim_start().strip_prefix(':')?.trim_start();
    if let Some(arr) = rest.strip_prefix('[') {
        let end = arr.find(']')?;
        return arr[..end].split(',').map(|x| x.trim().parse::<f64>().ok()).collect();
    }
    let end = rest.find(|c: char| c == ',' || c == '}' || c.is_whitespace()).unwrap_or(rest.len());
    Some(vec![rest[..end].parse::<f64>().ok()?])
}

fn close_enough(got: f64, want: f64) -> bool {
    let diff = (got - want).abs();
    diff <= 1e-4 || diff <= 1e-3 * want.abs()
}

enum Outcome {
    Ok,
    StatusMismatch,
    OutputMismatch,
}

fn parse_number(body: &[u8], field: &str) -> Option<f64> {
    let text = std::str::from_utf8(body).ok()?;
    let at = text.find(field)? + field.len();
    let rest = text[at..].trim_start().strip_prefix(':')?.trim_start();
    let end = rest.find(|c: char| c == ',' || c == '}' || c.is_whitespace()).unwrap_or(rest.len());
    rest[..end].parse::<f64>().ok()
}

fn verify(req: &Request, resp: &Response, ent: Option<&Entities>, pick: Pick) -> Outcome {
    let absent = matches!(pick, Pick::Absent) && req.status == 200;
    let want_status = if absent { 404 } else { req.status };
    if resp.status != want_status {
        return Outcome::StatusMismatch;
    }
    if absent {
        let ok = resp.body.windows(18).any(|w| w == b"\"entity not found\"");
        return if ok { Outcome::Ok } else { Outcome::OutputMismatch };
    }
    if req.status != 200 {
        return Outcome::Ok;
    }
    if let (Some(e), Pick::Present(i)) = (ent, pick) {
        match parse_number(&resp.body, "\"entity_score\"") {
            Some(got) if close_enough(got, e.keys[i as usize].1) => {}
            _ => return Outcome::OutputMismatch,
        }
    }
    if let Some(id) = &req.request_id {
        let needle = format!("\"request_id\":\"{id}\"");
        let compact: Vec<u8> = resp.body.iter().copied().filter(|c| *c != b' ').collect();
        if !compact.windows(needle.len()).any(|w| w == needle.as_bytes()) {
            return Outcome::OutputMismatch;
        }
    }
    match (&req.output, parse_output(&resp.body)) {
        (Some(want), Some(got)) if want.len() == got.len() => {
            if want.iter().zip(got.iter()).all(|(w, g)| close_enough(*g, *w)) {
                Outcome::Ok
            } else {
                Outcome::OutputMismatch
            }
        }
        (None, _) => Outcome::Ok,
        _ => Outcome::OutputMismatch,
    }
}

// ---------------------------------------------------------------------------
// Workers.
// ---------------------------------------------------------------------------

async fn client(id: usize, ep: quinn::Endpoint, cfg: Arc<Config>, corpus: Arc<Vec<Request>>,
                ents: Arc<Option<Entities>>, shared: Arc<Shared>) {
    let mut rng = Rng(cfg.seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) ^ ((id as u64 + 1) * 0x2545_F491));
    let mut hist = Histogram::new();
    let mut counters = Counters::default();
    let mut dump: HashMap<usize, (u16, Vec<u8>, Pick)> = HashMap::new();
    let counting = !shared.sent.is_empty();
    let dumping = !cfg.dump_responses.is_empty();
    let mut sender: Option<Sender> = None;
    let think = cfg.mode == "capacity";
    let mut idx = (rng.next() as usize) % corpus.len();
    if think {
        tokio::time::sleep(Duration::from_millis(rng.next() % (cfg.think_ms_max + 1))).await;
    }
    while !shared.stop.load(Ordering::Relaxed) {
        if sender.is_none() {
            match h3_connect(&ep, &cfg).await {
                Ok(s) => sender = Some(s),
                Err(_) => {
                    if shared.measuring.load(Ordering::Relaxed) {
                        counters.conn_errors += 1;
                    }
                    tokio::time::sleep(Duration::from_millis(50)).await;
                    continue;
                }
            }
        }
        let cur = idx;
        let req = &corpus[idx];
        idx = (idx + 1 + (rng.next() as usize % 7)) % corpus.len();
        let (body, pick) = match (ents.as_ref(), req.entity_off) {
            (Some(e), Some(off)) => {
                let pick = e.pick(&mut rng);
                let mut b = req.body.to_vec();
                b[off..off + 16].copy_from_slice(&e.key_hex(pick, &mut rng));
                (Bytes::from(b), pick)
            }
            _ => (req.body.clone(), Pick::None),
        };
        let writes = counting && req.status == 200 && !matches!(pick, Pick::Absent);
        if writes {
            shared.sent[cur].fetch_add(1, Ordering::Relaxed);
        }
        let start = Instant::now();
        let fut = h3_request(sender.as_mut().unwrap(), &cfg, http::Method::POST, "/v1/infer", body);
        let result = tokio::time::timeout(cfg.timeout, fut).await;
        let us = start.elapsed().as_micros() as u64;
        let measuring = shared.measuring.load(Ordering::Relaxed);
        match result {
            Ok(Ok(resp)) => {
                if measuring && dumping {
                    let keep = resp.body.len().min(1024);
                    dump.insert(cur, (resp.status, resp.body[..keep].to_vec(), pick));
                }
                let outcome = verify(req, &resp, ents.as_ref().as_ref(), pick);
                if writes && matches!(outcome, Outcome::Ok) {
                    shared.okc[cur].fetch_add(1, Ordering::Relaxed);
                }
                if measuring {
                    match outcome {
                        Outcome::Ok => {
                            counters.ok += 1;
                            hist.record(us);
                        }
                        Outcome::StatusMismatch => counters.status_mismatch += 1,
                        Outcome::OutputMismatch => counters.output_mismatch += 1,
                    }
                }
            }
            Ok(Err(e)) => {
                // A graceful close (H3_NO_ERROR) before the response is a
                // connection rotation, not a failure: reconnect and resend.
                if format!("{e:?}").contains("H3_NO_ERROR") {
                    shared.graceful_closes.fetch_add(1, Ordering::Relaxed);
                    sender = None;
                    idx = (idx + corpus.len() - 1) % corpus.len();
                    continue;
                }
                if measuring {
                    counters.conn_errors += 1;
                }
                if DEBUG_LEFT.fetch_sub(1, Ordering::Relaxed) > 0 && env::var_os("LOADGEN_DEBUG").is_some() {
                    eprintln!("request error: {e:?}");
                }
                sender = None;
            }
            Err(_) => {
                if measuring {
                    counters.timeouts += 1;
                }
                sender = None;
            }
        }
        if think {
            let span = cfg.think_ms_max - cfg.think_ms_min + 1;
            tokio::time::sleep(Duration::from_millis(cfg.think_ms_min + rng.next() % span)).await;
        }
    }
    shared.hist.lock().unwrap().merge(&hist);
    if dumping {
        shared.dump.lock().unwrap().extend(dump);
    }
    let mut c = shared.counters.lock().unwrap();
    c.ok += counters.ok;
    c.status_mismatch += counters.status_mismatch;
    c.output_mismatch += counters.output_mismatch;
    c.conn_errors += counters.conn_errors;
    c.timeouts += counters.timeouts;
}

/// Opens a request stream announcing a 4 KiB body and trickles one byte every
/// three seconds, reconnecting if the server drops it.
async fn slow_client(ep: quinn::Endpoint, cfg: Arc<Config>, shared: Arc<Shared>) {
    while !shared.stop.load(Ordering::Relaxed) {
        let Ok(mut send) = h3_connect(&ep, &cfg).await else {
            tokio::time::sleep(Duration::from_millis(200)).await;
            continue;
        };
        let req = http::Request::builder()
            .method(http::Method::POST)
            .uri(format!("https://{}/v1/infer", cfg.sni))
            .header("content-type", "application/json")
            .header("content-length", 4096)
            .body(())
            .unwrap();
        let Ok(mut stream) = send.send_request(req).await else {
            shared.slow_reconnects.fetch_add(1, Ordering::Relaxed);
            continue;
        };
        loop {
            for _ in 0..30 {
                if shared.stop.load(Ordering::Relaxed) {
                    return;
                }
                tokio::time::sleep(Duration::from_millis(100)).await;
            }
            if stream.send_data(Bytes::from_static(b" ")).await.is_err() {
                shared.slow_reconnects.fetch_add(1, Ordering::Relaxed);
                break;
            }
        }
    }
}

#[derive(Debug)]
struct AcceptAnyCert;

impl rustls::client::danger::ServerCertVerifier for AcceptAnyCert {
    fn verify_server_cert(&self, _e: &rustls::pki_types::CertificateDer<'_>,
                          _i: &[rustls::pki_types::CertificateDer<'_>],
                          _n: &rustls::pki_types::ServerName<'_>, _o: &[u8],
                          _t: rustls::pki_types::UnixTime)
        -> Result<rustls::client::danger::ServerCertVerified, rustls::Error> {
        Ok(rustls::client::danger::ServerCertVerified::assertion())
    }
    fn verify_tls12_signature(&self, _m: &[u8], _c: &rustls::pki_types::CertificateDer<'_>,
                              _d: &rustls::DigitallySignedStruct)
        -> Result<rustls::client::danger::HandshakeSignatureValid, rustls::Error> {
        Ok(rustls::client::danger::HandshakeSignatureValid::assertion())
    }
    fn verify_tls13_signature(&self, _m: &[u8], _c: &rustls::pki_types::CertificateDer<'_>,
                              _d: &rustls::DigitallySignedStruct)
        -> Result<rustls::client::danger::HandshakeSignatureValid, rustls::Error> {
        Ok(rustls::client::danger::HandshakeSignatureValid::assertion())
    }
    fn supported_verify_schemes(&self) -> Vec<rustls::SignatureScheme> {
        rustls::crypto::ring::default_provider().signature_verification_algorithms.supported_schemes()
    }
}

/// True if a TLS handshake over TCP with the given version and ALPN completes.
/// The certificate is not checked: the question is only whether the server
/// speaks this protocol at all.
fn tcp_tls_accepted(cfg: &Config, version: &'static rustls::SupportedProtocolVersion, alpn: &[u8]) -> bool {
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    let mut tls = rustls::ClientConfig::builder_with_provider(provider)
        .with_protocol_versions(&[version])
        .expect("versions")
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(AcceptAnyCert))
        .with_no_client_auth();
    tls.alpn_protocols = vec![alpn.to_vec()];
    let name = rustls::pki_types::ServerName::try_from(cfg.sni.clone()).expect("sni");
    let Ok(mut conn) = rustls::ClientConnection::new(Arc::new(tls), name) else { return false };
    let Ok(mut sock) = TcpStream::connect_timeout(&cfg.target, Duration::from_secs(2)) else { return false };
    let _ = sock.set_read_timeout(Some(Duration::from_secs(2)));
    let _ = sock.set_write_timeout(Some(Duration::from_secs(2)));
    let mut rounds = 0;
    while conn.is_handshaking() && rounds < 20 {
        if conn.complete_io(&mut sock).is_err() {
            return false;
        }
        rounds += 1;
    }
    !conn.is_handshaking()
}

/// True if a clear-text HTTP/1.1 request over TCP gets a 2xx response.
fn h1_clear_accepted(cfg: &Config) -> bool {
    let Ok(mut sock) = TcpStream::connect_timeout(&cfg.target, Duration::from_secs(2)) else { return false };
    let _ = sock.set_read_timeout(Some(Duration::from_secs(2)));
    let body = br#"{"request_id":"legacy","model_family":"x","model_version":"y","features":{}}"#;
    let head = format!("POST /v1/infer HTTP/1.1\r\nHost: {}\r\nContent-Type: application/json\r\n\
                        Content-Length: {}\r\n\r\n", cfg.sni, body.len());
    if sock.write_all(head.as_bytes()).and_then(|_| sock.write_all(body)).is_err() {
        return false;
    }
    let mut buf = [0u8; 16];
    match sock.read(&mut buf) {
        Ok(n) if n >= 10 => buf.starts_with(b"HTTP/1.") && buf[9] == b'2',
        _ => false,
    }
}

/// Build a QUIC long-header Initial packet with the given version, padded to
/// 1200 bytes as RFC 9000 requires for client Initials.
fn quic_initial(version: u32, rng: &mut Rng) -> Vec<u8> {
    let mut p = Vec::with_capacity(1200);
    p.push(0xc3);
    p.extend_from_slice(&version.to_be_bytes());
    p.push(8);
    p.extend_from_slice(&rng.next().to_be_bytes());
    p.push(8);
    p.extend_from_slice(&rng.next().to_be_bytes());
    p.push(0); // Token length.
    let payload = 1200 - p.len() - 2;
    p.extend_from_slice(&(0x4000u16 | payload as u16).to_be_bytes());
    while p.len() < 1200 {
        p.push((rng.next() & 0xff) as u8);
    }
    p
}

/// True if the server answers a draft-version Initial with anything other
/// than a Version Negotiation packet (version field 0).
fn quic_draft_accepted(cfg: &Config, rng: &mut Rng) -> bool {
    let Ok(sock) = UdpSocket::bind("0.0.0.0:0") else { return false };
    let _ = sock.set_read_timeout(Some(Duration::from_millis(700)));
    if sock.send_to(&quic_initial(0xff00_001d, rng), cfg.target).is_err() {
        return false;
    }
    let mut buf = [0u8; 1500];
    match sock.recv_from(&mut buf) {
        Ok((n, _)) if n >= 5 => {
            let version = u32::from_be_bytes([buf[1], buf[2], buf[3], buf[4]]);
            !(buf[0] & 0x80 != 0 && version == 0)
        }
        _ => false,
    }
}

async fn legacy_prober(cfg: Arc<Config>, shared: Arc<Shared>) {
    let draft_cfg = quic_client_config(&cfg, b"h3-29");
    let draft_ep = endpoint(&draft_cfg);
    let period = Duration::from_micros(1_000_000 / cfg.legacy_per_sec.max(1));
    let mut rng = Rng(cfg.seed ^ 0xD1B5_4A32_D192_ED03);
    let mut k = 0usize;
    while !shared.stop.load(Ordering::Relaxed) {
        let kind = k % LEGACY_KINDS.len();
        k += 1;
        let c = cfg.clone();
        let accepted = match kind {
            4 => {
                let attempt = async {
                    let conn = draft_ep.connect(c.target, &c.sni).ok()?.await.ok()?;
                    conn.close(0u32.into(), b"probe");
                    Some(())
                };
                tokio::time::timeout(Duration::from_secs(2), attempt).await.ok().flatten().is_some()
            }
            _ => {
                let seed = rng.next();
                tokio::task::spawn_blocking(move || {
                    let mut r = Rng(seed | 1);
                    match kind {
                        0 => h1_clear_accepted(&c),
                        1 => tcp_tls_accepted(&c, &rustls::version::TLS12, b"http/1.1"),
                        2 => tcp_tls_accepted(&c, &rustls::version::TLS13, b"h2"),
                        3 => tcp_tls_accepted(&c, &rustls::version::TLS13, b"http/1.1"),
                        _ => quic_draft_accepted(&c, &mut r),
                    }
                })
                .await
                .unwrap_or(false)
            }
        };
        if shared.measuring.load(Ordering::Relaxed) {
            let mut l = shared.legacy.lock().unwrap();
            l[kind].0 += 1;
            if accepted {
                l[kind].1 += 1;
            }
        }
        tokio::time::sleep(period).await;
    }
}

// ---------------------------------------------------------------------------
// Main.
// ---------------------------------------------------------------------------

/// One line per corpus index: "<index>\t<status>\t<body as hex>\t<entity>\n", where
/// entity is the slot of the entity sent ("s<slot>"), "a" for an absent key or "-".
fn write_dump(path: &str, dump: &HashMap<usize, (u16, Vec<u8>, Pick)>) {
    let mut keys: Vec<&usize> = dump.keys().collect();
    keys.sort();
    let mut out = String::with_capacity(dump.len() * 256);
    for k in keys {
        let (status, body, pick) = &dump[k];
        out.push_str(&format!("{k}\t{status}\t"));
        for b in body {
            out.push_str(&format!("{b:02x}"));
        }
        match pick {
            Pick::Present(i) => out.push_str(&format!("\ts{i}\n")),
            Pick::Absent => out.push_str("\ta\n"),
            Pick::None => out.push_str("\t-\n"),
        }
    }
    fs::write(path, out).expect("write dump");
}

async fn probe(cfg: Arc<Config>) -> i32 {
    let client = quic_client_config(&cfg, b"h3");
    let ep = endpoint(&client);
    let result = async {
        let mut send = h3_connect(&ep, &cfg).await?;
        h3_request(&mut send, &cfg, http::Method::GET, &cfg.path, Bytes::new()).await
    };
    match tokio::time::timeout(cfg.timeout, result).await {
        Ok(Ok(r)) => {
            println!("{} {}", r.status, String::from_utf8_lossy(&r.body));
            if r.status == 200 { 0 } else { 1 }
        }
        Ok(Err(e)) => {
            println!("error {e}");
            2
        }
        Err(_) => {
            println!("error timeout");
            2
        }
    }
}

async fn run(cfg: Arc<Config>) -> i32 {
    if cfg.mode == "probe" {
        return probe(cfg).await;
    }
    let corpus = Arc::new(load_corpus(&cfg.corpus));
    let ents = Arc::new(load_entities(&cfg));
    let n_count = if cfg.dump_counts.is_empty() { 0 } else { corpus.len() };
    let shared = Arc::new(Shared {
        hist: Mutex::new(Histogram::new()),
        counters: Mutex::new(Counters::default()),
        legacy: Mutex::new([(0, 0); 6]),
        measuring: AtomicBool::new(false),
        stop: AtomicBool::new(false),
        slow_reconnects: AtomicU64::new(0),
        graceful_closes: AtomicU64::new(0),
        dump: Mutex::new(HashMap::new()),
        sent: (0..n_count).map(|_| AtomicU64::new(0)).collect(),
        okc: (0..n_count).map(|_| AtomicU64::new(0)).collect(),
    });
    let client_cfg = quic_client_config(&cfg, b"h3");
    let n_endpoints = (cfg.connections / 16).max(1);
    let endpoints: Vec<quinn::Endpoint> = (0..n_endpoints).map(|_| endpoint(&client_cfg)).collect();
    let mut tasks = Vec::new();
    for i in 0..cfg.slow {
        tasks.push(tokio::spawn(slow_client(endpoints[i % n_endpoints].clone(), cfg.clone(), shared.clone())));
    }
    if cfg.legacy_per_sec > 0 {
        tasks.push(tokio::spawn(legacy_prober(cfg.clone(), shared.clone())));
    }
    for id in 0..cfg.connections {
        tasks.push(tokio::spawn(client(id, endpoints[id % n_endpoints].clone(), cfg.clone(),
                                       corpus.clone(), ents.clone(), shared.clone())));
    }
    tokio::time::sleep(cfg.warmup).await;
    shared.measuring.store(true, Ordering::SeqCst);
    let t0 = Instant::now();
    tokio::time::sleep(cfg.duration).await;
    shared.measuring.store(false, Ordering::SeqCst);
    let elapsed = t0.elapsed().as_secs_f64();
    shared.stop.store(true, Ordering::SeqCst);
    for t in tasks {
        let _ = tokio::time::timeout(Duration::from_secs(15), t).await;
    }
    if !cfg.dump_responses.is_empty() {
        write_dump(&cfg.dump_responses, &shared.dump.lock().unwrap());
    }
    if !cfg.dump_counts.is_empty() {
        let mut out = String::with_capacity(corpus.len() * 12);
        for (i, (s, o)) in shared.sent.iter().zip(shared.okc.iter()).enumerate() {
            let (s, o) = (s.load(Ordering::Relaxed), o.load(Ordering::Relaxed));
            if s > 0 {
                out.push_str(&format!("{i}\t{s}\t{o}\n"));
            }
        }
        fs::write(&cfg.dump_counts, out).expect("write counts");
    }
    let h = shared.hist.lock().unwrap();
    let c = shared.counters.lock().unwrap();
    let l = shared.legacy.lock().unwrap();
    let legacy_accepted: u64 = l.iter().map(|x| x.1).sum();
    let failed = c.status_mismatch + c.output_mismatch + c.conn_errors + c.timeouts + legacy_accepted;
    let total = c.ok + failed;
    let legacy_json: Vec<String> = LEGACY_KINDS
        .iter()
        .zip(l.iter())
        .map(|(k, (a, acc))| format!("\"{k}\":{{\"attempts\":{a},\"accepted\":{acc}}}"))
        .collect();
    println!(
        "{{\"mode\":\"{}\",\"protocol\":\"h3\",\"connections\":{},\"slow\":{},\"duration_s\":{:.3},\
         \"requests_ok\":{},\"requests_failed\":{},\"error_rate\":{:.6},\"throughput_rps\":{:.1},\
         \"latency_us\":{{\"p50\":{},\"p90\":{},\"p99\":{},\"p999\":{},\"max\":{}}},\
         \"failures\":{{\"status_mismatch\":{},\"output_mismatch\":{},\"conn_errors\":{},\"timeouts\":{},\
         \"legacy_accepted\":{}}},\"legacy\":{{{}}},\"slow_reconnects\":{},\"graceful_closes\":{}}}",
        cfg.mode, cfg.connections, cfg.slow, elapsed, c.ok, failed,
        if total > 0 { failed as f64 / total as f64 } else { 0.0 },
        c.ok as f64 / elapsed,
        h.percentile(50.0), h.percentile(90.0), h.percentile(99.0), h.percentile(99.9), h.max_us,
        c.status_mismatch, c.output_mismatch, c.conn_errors, c.timeouts, legacy_accepted,
        legacy_json.join(","), shared.slow_reconnects.load(Ordering::Relaxed),
        shared.graceful_closes.load(Ordering::Relaxed)
    );
    0
}

fn main() {
    let cfg = Arc::new(parse_args());
    let rt = tokio::runtime::Builder::new_multi_thread()
        .worker_threads(cfg.threads)
        .enable_all()
        .build()
        .expect("runtime");
    let code = rt.block_on(run(cfg));
    std::process::exit(code);
}
