# Submission, Repository, and AI-Usage Policy

**Status:** Current v1.0
**Applies to:** Phase 1 and Phase 2

---

## 1. Repository setup

1. Fork the organiser starter repository (`<org>/inference-hackathon-starter`) into your own GitHub account. It contains the rule checker, the CI and release workflows, the local test kit, and templates for `REPORT.md`, `DESIGN.md`, `RESULTS.md`, `AI_USAGE.md` and `transcripts/`.
2. The fork must be **private**. Other candidates must not be able to read it. If your GitHub plan or the upstream's visibility prevents a private fork, create a private repository with "Use this template" instead and keep the upstream as a remote. Both are accepted.
3. Add the organiser account `<org-reviewers>` as a collaborator with **Read** access. This must happen within **24 hours of your first commit**, and no later than day P1-1.
4. Register the repository URL and your GitHub username on the submission form on day P1-0 or P1-1.
5. All work happens in this repository from the start. Do not develop elsewhere and push a squashed result at the end.
6. **Repository size.** The Git repository must stay at or below **1 GiB**
   (Git data, excluding Git LFS; LFS is not permitted). CI checks the size on
   every push, the organisers' monitor checks it daily, and the submission
   fetch refuses a larger repository. A repository over the limit is
   non-compliant until it is reduced.

### 1.1 History rules

- **No force-pushes to `main`** and no history rewriting after access is granted. Organisers snapshot repositories daily. A history that differs from an earlier snapshot is treated as an integrity issue.
- Branches are fine. Whatever is on `main` at the submission tag is what is scored. Unmerged branches may be read for context.
- Commit as you go. Commit history is scored (`phase-1-http-server.md` §6.3 D). A single large commit at the end scores 0 for that component.
- Commits substantially written by an AI tool should carry a trailer naming the tool and model, and the session it came from, for example:

```
Add epoll accept loop with SO_REUSEPORT per worker

AI-Assisted: claude-code / claude-opus-5-5
AI-Session: transcripts/2026-11-20-claude-code-epoll.jsonl
```

## 2. Submission procedure

Submissions are compiled binaries, published from your repository by the provided release workflow (`.github/workflows/release.yml`). Do not upload binaries by hand.

**Practice runs.**
- Phase 1: run `p1score practice` on your own machine as often as you like (`phase-1-http-server.md` §7.2). To practise against a release, push a tag `p1-practice-<n>`; the workflow builds `server-linux-amd64` offline from `Dockerfile.build`, runs `rulecheck`, and publishes a release.
- Phase 2: practice runs on the organisers' benchmark harness (`phase-2-inference-engine.md` §9).

**Final submission.** Before the deadline:

1. Push the tag `phase1-submission` (Phase 2: `phase2-submission`) on the commit you want scored.
2. Wait for the release workflow to succeed. CI must be green on that commit.
3. Enter the commit SHA on the submission form. The SHA, not the tag, is authoritative.
4. **Phase 1 only:** run an official `p1score` session against the `phase1-submission` release on a team member's own machine (`phase-1-http-server.md` §8.2) and upload the signed `p1score-result.json` to EvalAI before the deadline, where it is verified and posted to the public leaderboard. You may upload several sessions; the last one uploaded before the deadline counts.
5. Commits after the tag are ignored for scoring but may be read.

**What the organisers verify:**

| Check | How |
|---|---|
| Checksum | `server-linux-amd64` matches `server-linux-amd64.sha256` and is at most 64 MiB in Phase 1 or 256 MiB in Phase 2 |
| Provenance | A GitHub build attestation where available (public repos, Enterprise Cloud). Otherwise, the asset must have been uploaded by `github-actions[bot]`, that is by your release workflow. |
| Rules | The canonical `rulecheck` image on the tagged commit and on the binary |
| Rebuild | The binary is rebuilt from the tagged commit with `docker build --network=none -f Dockerfile.build`. A failed rebuild, or a rebuilt binary that does not behave like the submitted one, triggers an integrity review. In Phase 2 both are benchmarked; a throughput gap of more than 10% triggers a review. |
| Scored session (Phase 1) | The signed `p1score` result and the session recorded by the scoring service are verified: signatures, the binary hash against the release, the machine profile, and the consistency of the uploaded data. The organisers may re-run any release on their own hardware to confirm it. |

**Required files at the tagged commit:**

| File | Content |
|---|---|
| `README.md` | How to build, run and test; stack and versions |
| `hackathon.toml` | Language and source directories |
| `Dockerfile.build` | Offline build contract; base images pinned by digest |
| `REPORT.md` (Phase 1) | Technical report: at most one page, fewer than 1 000 words, the optimisations applied and their measured effect |
| `DESIGN.md`, `RESULTS.md` (Phase 2) | Per the Phase 2 deliverables section |
| `AI_USAGE.md` | Disclosure per §3 |
| `transcripts/` | Full transcripts per §4 |
| `results/` | Raw `loadgen`, `conformance.py` and `p1score` outputs referenced from `REPORT.md` (Phase 1) or `RESULTS.md` (Phase 2) |

**Rule disputes.** If you believe `rulecheck` reports a false positive, open an issue labelled `rulecheck` in your repository with the finding and a minimal example. The organisers rule on it within one working day. The canonical image's result, adjusted only by such rulings, is final.

## 3. AI usage disclosure (`AI_USAGE.md`)

AI tools are allowed: coding agents (Claude Code, Codex, Cursor agent, Aider, Copilot agent, etc.), chat assistants, and inline completion. Every team must disclose whether it used AI tools or not. In Phase 1, the organisers also consider whether and how you used AI tools and other development tools: this is component C, 20 of the 70 points (`phase-1-http-server.md` §8.4). In Phase 2, the disclosure is scored on completeness only (`phase-2-inference-engine.md` §13).

If you used no AI tools at all, `AI_USAGE.md` must say so explicitly and be signed off with your name and date. Inline completion still counts as AI use. The organisers verify a no-AI declaration against your git history and code churn: how often you commit, how large each change is, and how the commits behave. If you declare no AI use, commit your progress to the repository regularly, in small steps, so that the history can be verified. Deliberate concealment is disqualification under §5.

### 3.1 Required content

**Summary table**, one row per tool and model:

| Tool | Model ID(s) | Sessions | Input tokens | Output tokens | Cache read / write tokens | Cost (USD, if known) | How totals were obtained |
|---|---|---|---|---|---|---|---|
| Claude Code 2.x | claude-opus-5-5 | 14 | 3 210 000 | 412 000 | 18 400 000 / 960 000 | 61.20 | `/cost` per session + `ccusage` export in `transcripts/usage/` |
| Cursor | gpt-5 (via Cursor) | 6 | not exposed | not exposed | n/a | n/a | Cursor usage dashboard screenshot in `transcripts/usage/` |
| GitHub Copilot | inline completion | n/a | n/a | n/a | n/a | n/a | Enabled in editor for whole build window |

- Use exact model IDs as the tool reports them, not marketing names.
- Where a tool does not expose token counts, write "not exposed" and attach whatever usage evidence the tool does offer (dashboard export, invoice line, screenshot).
- Totals must reconcile with the per-session rows in §3.1 below and the raw usage files.

**Session log**, one row per session:

| Date | Tool / model | Transcript file | Tokens in / out | Goal of session | What was kept |
|---|---|---|---|---|---|
| 2026-11-20 | claude-code / claude-opus-5-5 | `transcripts/2026-11-20-claude-code-epoll.jsonl` | 410k / 38k | Replace thread-per-connection with epoll workers | Accept loop and worker split kept; agent's buffer pool replaced by hand after profiling |

**Narrative** (half a page is enough):

- What you used AI for and what you did yourself.
- One example where the AI output was wrong or slow and how you found out.
- What you verified independently (benchmarks, edge-case tests, reading generated code).

### 3.2 Obtaining token counts

Common sources, non-exhaustive:

| Tool | Where the numbers are |
|---|---|
| Claude Code | `/cost` at the end of each session; session JSONL files under `~/.claude/projects/<project>/` contain per-message usage. Tools such as `ccusage` aggregate them. |
| Codex CLI | Session logs under `~/.codex/sessions/`, which include token usage events |
| Aider | `/tokens` and the cost line printed per message; `.aider.chat.history.md` |
| Cursor, Windsurf, Copilot | Account usage dashboards. Export or screenshot them. |
| Web chat (ChatGPT, Claude.ai, Gemini) | Token counts are not exposed. Report "not exposed" and submit the full conversation export. |
| Direct API use | Provider usage console export filtered to the build window, plus your own request logs if any |

Commit raw usage evidence to `transcripts/usage/`.

## 4. Transcripts (`transcripts/`)

### 4.1 What must be submitted

- **Every** AI session that contributed to the submission in any way, including sessions whose output was discarded, exploratory chats about design, and debugging sessions. "Contributed" is interpreted broadly.
- The **entire** session, from first prompt to last response, including tool calls and tool results where the tool records them.
- In the tool's **native export format** where one exists (Claude Code and Codex JSONL session files, Aider history markdown, ChatGPT / Claude.ai conversation export JSON). A rendered Markdown copy may be added for readability but does not replace the native file.
- Inline completion (Copilot, Cursor Tab) produces no transcript. Declare it in `AI_USAGE.md` instead.

### 4.2 File naming

```
transcripts/
  YYYY-MM-DD-<tool>-<short-topic>.<ext>
  usage/
    <raw usage exports and screenshots>
  INDEX.md          # optional; the session log in AI_USAGE.md is sufficient
```

### 4.3 Redaction

- Transcripts must be **unedited**. The only permitted change is redacting secrets: API keys, passwords, tokens, personal data unrelated to the work.
- Replace each redaction with `[REDACTED: <reason>]` and list every redaction (file and reason) in `AI_USAGE.md`.
- Removing prompts, responses, or tool output for any other reason is an integrity violation.

### 4.4 Size

If transcripts exceed 100 MB in total, commit them with Git LFS or as compressed archives (`.jsonl.zst`, `.tar.zst`) and say so in `AI_USAGE.md`.

### 4.5 How organisers use transcripts

- To check that the disclosed tools, models, and token totals are consistent with the transcripts and commits.
- To check that commits marked as AI-assisted correspond to a session, and that large unexplained code drops are not undisclosed AI output.
- In Phase 1, to assess how you used AI tools (component C).
- In Phase 2, to prepare walkthrough questions. Expect to be asked about code an agent wrote for you.
- Transcripts are not scored for prompting style. They are confidential to the organising panel and will not be published or shared with other candidates.

## 5. Integrity review

The following lead to **disqualification from both phases**:

- Undisclosed AI use, including omitted sessions, materially under-reported token usage, edited transcripts, or removing `AI-Assisted:`/`AI-Session:` trailers to hide a session. The organisers monitor commit history and code churn; concealment is treated as undisclosed use.
- Fabricated or materially misrepresented benchmark results. Numbers in `REPORT.md` and `RESULTS.md` must come from committed raw outputs.
- Code copied from another team, or shared between teams. Building on existing open-source projects is allowed, but only as git submodules under `dependencies/`; existing code copied into your own source directories and presented as your team's work is an integrity violation.
- Hardcoding sample-manifest or corpus specifics, caching responses keyed on request content, or detecting or adapting to the benchmark.
- Submitting a binary that was not built from the tagged commit, or a binary that tries to escape or probe the benchmark sandbox.
- Modifying `p1score`, its inputs, its environment or its results, or misrepresenting the machine an official session ran on.
- Rewriting repository history after access was granted.
- Being unable, in the Phase 2 walkthrough, to explain core parts of the submission at a basic level.

Honest mistakes in disclosure (a forgotten short session, an approximate token count clearly labelled as such) can be corrected once, within 24 hours of the organisers asking, without penalty.

## 6. Organiser checklist (internal)

- [ ] Create starter repo with test kit and templates; decide fork vs template-private-repo instructions after confirming fork visibility on the chosen GitHub plan.
- [ ] Create `<org-reviewers>` account; run `organiser/monitor/` daily for history snapshots, commit ingestion, the 1 GiB size check and the AI/churn flags.
- [ ] Phase 1: build per-team signed `p1score` releases, deploy the scoring service and pin the baseline image digest before P1-0 (`organiser/scorer/README.md`).
- [ ] Phase 2: publish the benchmark host spec and container limits. The nginx baseline is measured in each official run on that host, not published as a fixed table.
- [ ] Build and publish the canonical `rulecheck` image (`starter/tools/rulecheck/Dockerfile`) and pin its digest.
- [ ] Phase 2: set up the practice queue (`organiser/runner/practice_queue.py`) on cron, with `repos.csv` filled from registrations.
- [ ] Generate a fresh corpus for every Phase 2 practice and official run (`organiser/corpus/gen_corpus.py`); in Phase 1 the scoring service issues a fresh seed per session. Never store seeds where candidates can see them.
- [ ] Script the transcript consistency check: per-repo totals in `AI_USAGE.md` vs sums from submitted JSONL usage records.
