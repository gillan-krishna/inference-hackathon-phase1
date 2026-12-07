# Results

## Machine
CPU model, cores used by the server, cores used by the load generator, RAM, OS, kernel.
Paste `results/<run>/machine.txt`.

## Commands
The exact commands you ran (normally `kit/qualify.py` for the nginx comparison,
`kit/run_local_benchmark.sh` for the full load shape, plus any changes).

## Runs
| Run | Commit | Throughput (rps) | p50 | p99 | Capacity (users) | Raw output |
|---|---|---|---|---|---|---|

Include your final run and at least two earlier runs. Every number must come
from a file committed under `results/`.

## Practice runs on the benchmark host
Copy the result comments from your `benchmark` issue.

## What moved the numbers
What you tried, what helped, what did not, and how you measured it.
