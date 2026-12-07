#!/usr/bin/env python3
"""Make a local entity store for development (Phase 1 §4.8).

    make_store.py OUT_DIR [--entities 50000] [--seed 1]

Writes OUT_DIR/entities.store (mount it as DATA_DIR) and OUT_DIR/entities.keys,
the load generator's input (loadgen --entities). The layout is exactly the
benchmark's; the values are not (every session generates its own store, much
larger than this sample). 50 000 entities is about 80 MB.
"""
import argparse
import random
import struct
from array import array
from pathlib import Path

HEADER = 4096


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("out_dir")
    ap.add_argument("--entities", type=int, default=50_000)
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    rng = random.Random(args.seed)
    n = args.entities
    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    records_off = -(-(HEADER + 16 * n) // HEADER) * HEADER
    index = bytearray()
    keys = bytearray()
    with open(out / "entities.store", "wb") as fh:
        fh.seek(records_off)
        off = records_off
        for i in range(n):
            key = (i << 32) | rng.getrandbits(32)
            count = (rng.randrange(128) + 1) << rng.randrange(5)
            vals = array("f", (rng.uniform(-1000.0, 1000.0) for _ in range(count)))
            rec = struct.pack("<QII", key, count, 0) + vals.tobytes()
            rec += bytes(-len(rec) % 8)
            fh.write(rec)
            index += struct.pack("<QQ", key, off)
            keys += struct.pack("<Qd", key, sum(vals))
            off += len(rec)
        fh.seek(0)
        fh.write(b"P1STORE1" + struct.pack("<4Q", n, HEADER, records_off, off))
        fh.seek(HEADER)
        fh.write(index)
    (out / "entities.keys").write_bytes(keys)
    print("%s: %d entities, %d bytes" % (out / "entities.store", n, off))


if __name__ == "__main__":
    main()
