# Technical report (Phase 1)

At most one page and fewer than 1 000 words. Every number must come from a raw
output committed under `results/`; link it.

## Machine
Machine, CPU, cores, RAM, disk, OS, Docker. Paste the profile from `p1score check`.

## Architecture
In a few sentences: threads and cores, connection handling, request path.
What you built on (`dependencies/`) and what you wrote.

## Optimisations applied
| Optimisation | Why | Before | After | Raw output |
|---|---|---|---|---|

Cover at least: the request path (QUIC/HTTP/3, JSON), entity-store reads,
sink writes, and scaling from 1 to 4 cores.

## What did not work

## Known limitations and what changes for Phase 2
