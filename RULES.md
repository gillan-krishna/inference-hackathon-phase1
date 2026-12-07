# Development Rules

These rules apply to every line of code you write for the hackathon, in both
phases. They are hard rules: **R3** and **R9** are checked by `rulecheck` on
every commit in CI and again by the organisers on the commit you tag, and a
submission that fails either does not qualify. **R10** is checked in the Phase 2
code walkthrough.

The rule set is **R3, R9 and R10**. R1, R2 and R4 to R8 from earlier drafts are
withdrawn; do not design around them.

Code you did not write is not checked:

- **Existing projects you build on** go in `dependencies/<name>/` as **git
  submodules**. Nothing under `dependencies/` is checked against R3, and that
  includes any patches you make to that code. Only the code your team writes on
  top of it is checked.
- Package-manager vendoring (`cargo vendor`, `go mod vendor` and similar) goes
  in `vendor/` and is not checked either (see R9).
- Tests under `tests/` are not checked.

## R3. All memory allocation in one file, at most 4 GiB

All memory allocation code must live in **one file**, and only that file may
allocate or free memory. The file must be called from `main` at the start of the
server, and its allocation functions may be used throughout the server's
lifetime. No other source file may allocate or free memory.

Allowed filenames for the allocation file:

| Language | Allocation file |
|---|---|
| C | `alloc.c` (declarations in `alloc.h`) |
| C++ | `alloc.cpp` (declarations in `alloc.hpp`) |
| Rust | `alloc.rs` |
| Zig | `alloc.zig` |
| Go | `alloc.go` |
| Java | `Alloc.java` |
| C# | `Alloc.cs` |
| Kotlin | `Alloc.kt` |
| Haskell | `Alloc.hs` |
| Cython | `alloc.pyx` (declarations in `alloc.pxd`) |

The allocation file must define a function named `alloc_init` (in Java, C# and
Kotlin, a static method `Alloc.alloc_init`; in Haskell and Cython, the function
`alloc_init`). `main` must call it before the server starts accepting requests.
All allocation and free functions used by the rest of the program must be
declared in this file and implemented here.

The server may use at most **4 GiB of memory in total**. The benchmark enforces
this with a cgroup memory limit; exceeding it fails the run. The limit applies to
every language. For a garbage-collected language, the runtime's own internal
allocation is outside this source rule, but every explicit allocation (`new`,
`make`, collection construction, `malloc`, and similar) must still be in the
allocation file.

Keep the allocation file small and focused. It is the one place a reviewer can
audit every allocation and every free in the program.

## R9. Static binary, vendored dependencies, strictest warnings

- The submission is one statically linked linux/amd64 ELF executable.
- Every dependency's source is in the repository, so the build runs with
  networking disabled:
  - an existing project you build on is a git submodule in
    `dependencies/<name>/`, pinned to a commit and listed in `.gitmodules`.
    The submodule's URL must be readable by the organisers. You may patch it:
    commit the change in the submodule (pointing at your own fork), or keep
    patch files in `dependencies/patches/` that `Dockerfile.build` applies;
  - other vendored source is in `vendor/<name>/` with a `VENDOR.md` stating
    its upstream URL, version and sha256 (package-manager vendor directories
    such as `cargo vendor` output need no `VENDOR.md`).
- All compiler warnings are enabled at the strictest setting and treated as
  errors, from the first commit. The exact flags per language are in
  `tools/rulecheck/README.md`.

## R10. You understand every line you submit

Code that is not from a well-known, established open-source project must be
read and understood by you. AI tools may write code for you, but you must be
able to explain any part of it in the Phase 2 walkthrough. Not being able to
explain your own submission is treated as a failed rule.

## Repository size

The Git repository must stay at or below **1 GiB**. This keeps the daily
history snapshots small and the submission reproducible. The CI workflow fails
above the limit, and the organisers' monitor flags it. Do not commit generated
data or large binaries; Git LFS is not permitted.

## No R3 exemptions

R3 applies to every language. There is no exemption for garbage-collected
languages or for Rust. A garbage-collected runtime may allocate internally, but
every explicit allocation in your source must still be in the allocation file,
and the 4 GiB limit applies to the process.

## Disputes

If you believe `rulecheck` reports a false positive, open an issue in your
repository labelled `rulecheck` with the finding and a minimal example. The
organisers decide, and the organisers' run of the canonical image is final.
Do not restructure working code around a suspected false positive without
asking first.
