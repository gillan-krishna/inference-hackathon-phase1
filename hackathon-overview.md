# Hackathon Overview: Two-Phase Structure

**Status:** Current v1.0
**Structure:** Two phases. Phase 1 is the qualifying HTTP server round; Phase 2 is the standalone inference engine in `phase-2-inference-engine.md`.

---

## 1. Why two phases

The full problem (JSON ingestion, routing and GBDT inference, benchmarked on AWS bare metal) is expensive to run and to judge. Splitting it lets us:

- **Screen cheaply.** Teams are screened on the HTTP ingestion layer, which is cheap to test locally and to re-run centrally.
- **Save the bare-metal budget.** Phase 1 is scored on the teams' own machines with a signed scorer, against nginx on the same machine. Bare metal is spent only in Phase 2, on teams that have already shipped a correct, fast server that beats a stock nginx baseline by 20% on throughput, p50 and p99 at 1, 2 and 4 cores.
- **See how teams work** before committing them to a two-week build: commit history, benchmarking discipline, adherence to the development rules, and use of AI tools.

| | Phase 1 | Phase 2 |
|---|---|---|
| Problem | HTTP server: ingest, validate, route, look up an on-disk entity store, write sink files, respond (`phase-1-http-server.md`) | Full inference engine (`phase-2-inference-engine.md`) |
| Who | Teams of 1 to 3 | The same teams, carried over from Phase 1 |
| Duration | 7 days | 14 days plus benchmark day |
| What is submitted | The repository (shared with the organisers), a static linux/amd64 binary released from it, the signed `p1score` result on EvalAI (public leaderboard), and a one-page technical report | A static linux/amd64 binary, published from the team's repository, and its design note and results |
| Benchmark | The organisers' signed scorer (`p1score`, for Windows, macOS and Linux) runs the release binary on a team member's own laptop or desktop, against nginx on the same machine and a freshly seeded load: 10 rounds at 1, 2 and 4 cores | Official run on `c7i.metal-24xl` |
| Minimum bar | Beat nginx on the same machine by at least 20% on throughput, p50 and p99 at each core count | n/a |
| Outcome | Qualification for Phase 2 (every team that passes the gates) | Final leaderboard |

## 2. Timeline

| Day | Milestone |
|---|---|
| P1-0 | Phase 1 problem, starter repository (rule checker, kit, workflows) and `p1score` released; teams of 1 to 3 register |
| P1-1 | Deadline to grant organisers read access (within 24 h of first commit) |
| P1-0 to P1-7 | Practice sessions with `p1score` on the teams' own machines, unlimited; official sessions any time before the deadline |
| P1-7 | Phase 1 submission deadline: `phase1-submission` tag and release, `REPORT.md`, signed `p1score` result on EvalAI |
| P1-8 to P1-10 | Session verification, rebuild checks, rule checks, spot re-runs on organiser hardware, transcript review |
| P1-11 | Phase 2 cohort announced: the teams that qualified in Phase 1 |
| P2-0 | Phase 2 starts (`phase-2-inference-engine.md` §15) |
| P2-14 | Phase 2 submission deadline |
| P2-15 | Benchmark day |

## 3. Rules common to both phases

1. **Languages.** Only ten compiled languages are allowed: C, C++, Zig, Rust, Haskell, Cython, Go, Java, C# and Kotlin. Java, C# and Kotlin must be compiled ahead of time to a native static executable.
2. **Development rules.** All code follows `RULES.md` (R3, R9 and R10).
   - R3 and R9 are checked by `rulecheck` in CI and by the organisers on the tagged commit. A failure is a gate failure. R10 is checked in the Phase 2 walkthrough.
   - There are no rule exemptions. R3 applies to every language, including the garbage-collected languages and Rust. The 4 GiB memory limit applies to every submission.
   - Existing projects a team builds on go in `dependencies/` as git submodules. That directory, including the team's patches to it, is not checked; only the team's own code is.
3. **Current protocols only.** Servers speak HTTP/3 over QUIC v1 with TLS 1.3 and nothing else. The benchmark load includes attempts with older HTTP, TLS and QUIC versions, which must be refused.
4. **Scored on 1, 2 and 4 cores.** The same submitted binary is benchmarked at three core counts and must come up and scale across them; design for multiple cores from the start.
5. **Binary submission, hidden load.**
   - Teams submit a static binary, never a service they deploy themselves.
   - It runs in a locked-down sandbox: on the team's own machine under the organisers' signed scorer in Phase 1, and on the organisers' bare-metal host in Phase 2.
   - The load comes from a corpus generated fresh for every run from a seed the organisers issue at run time.
6. **Repository.** Work happens in a private fork of the starter repository, with organisers granted read access from day one. Commit history is part of the submission and is scored.
7. **AI tools are allowed.** Coding agents, chat assistants and inline completion may all be used. They must be disclosed: tools, model IDs, token usage, and the complete, unedited transcripts, committed with the code.
8. **You must understand what you submit (R10).** In Phase 2, shortlisted teams do a code walkthrough. Not being able to explain your own submission is treated as a failed rule.
9. **Integrity.** These disqualify a team from both phases:
   - undisclosed AI use or edited transcripts;
   - fabricated benchmark numbers;
   - a binary that does not match its source;
   - code that detects the benchmark;
   - modifying the scorer, its inputs or its results, or misrepresenting the machine it ran on.

## 4. How Phase 1 feeds Phase 2

- Phase 1 score determines qualification. The Phase 2 leaderboard starts from zero for the 100 Phase 2 points.
- The Phase 1 performance component is carried into Phase 2 as the first tie-breaker. It is not added to the Phase 2 100 points.
- A team keeps its own Phase 1 code for Phase 2. Code provenance for Phase 2 is amended to include the team’s own Phase 1 code.
- Phase 1 is the place to build the HTTP layer the Phase 2 engine will sit behind. It is scored on Phase 1 requirements only.

## 5. Documents and code

| Path | Audience | Content |
|---|---|---|
| `hackathon-overview.md` | Everyone | This document |
| `phase-1-http-server.md` | Phase 1 teams | Problem, binary contract, conformance, benchmark, baseline gate, scoring |
| `phase-2-inference-engine.md` | Phase 2 teams | Complete, standalone Phase 2 problem: HTTP/3 ML inference engine |
| `submission-and-ai-policy.md` | Everyone | Repository, submission, AI disclosure, transcripts, integrity |
| `organizer-guide-phase1.md` | Organisers only | Phase 1 setup and runbook |
| `organizer-guide-phase2.md` | Organisers only | Phase 2 setup and runbook |
| `starter/` | Teams (forked) | `RULES.md`, `tools/rulecheck/`, `kit/`, workflows, templates, candidate guides |
| `starter/candidate-guide-phase1.md` | Phase 1 teams | Practical Phase 1 checklist |
| `starter/candidate-guide-phase2.md` | Phase 2 teams | Practical Phase 2 checklist |
| `organiser/` | Organisers only | Benchmark harness, corpus generator, nginx baseline, practice queue, EvalAI worker for public and private leaderboards (`organiser/README.md`) |
