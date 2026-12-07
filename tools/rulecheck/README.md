# rulecheck

Static checker for the hackathon development rules **R3** and **R9**. It is
built on the Cobra static analyser, pinned to a fixed commit in the
`Dockerfile`, with a per-language front end.

## Running it

```
docker build -t rulecheck tools/rulecheck
docker run --rm -v "$PWD:/work:ro" rulecheck . --binary build/server --build-log build.log
```

Options: `--lang` overrides `hackathon.toml`, `--json FILE` writes machine
readable results, `--binary` checks the built executable, `--build-log`
scans your build output for warnings. Exit status is 0 when every rule passes,
1 when any rule fails, 2 on usage errors.

Running outside Docker needs Python 3.11+, Cobra on `PATH` (or `COBRA_BIN`)
with `C_BASE` pointing at Cobra's `rules` directory, and for C/C++ `gcc`/`g++`.
Results from the Docker image are the ones that count.

## R3: all memory allocation in one file

R3 checks that:

- one of the allowed allocation files exists:
  `alloc.c`/`alloc.h`, `alloc.cpp`/`alloc.hpp`, `alloc.rs`, `alloc.zig`,
  `alloc.go`, `Alloc.java`, `Alloc.cs`, `Alloc.kt`, `Alloc.hs`, or
  `alloc.pyx`/`alloc.pxd`;
- that file defines a function named `alloc_init`;
- `main` calls `alloc_init`;
- no other source file contains an allocation or free call.

The allocation file is the only file where allocation and free calls are
allowed. The rule applies to every language; there are no exemptions for
garbage-collected languages or Rust.

The **4 GiB** memory limit is enforced by the benchmark's cgroup limit, not by
the static checker. Exceeding it fails the run.

Detection is token-based. It recognises the common allocation APIs for each
language (`malloc`/`free`, `new`/`delete`, `Box::new`, `Vec`, `make`, `append`,
`newIORef`, `PyMem_*`, and similar). A Kotlin constructor call or a Java static
factory that is not in the configured list may not be reported; the cgroup
limit still applies.

## R9: static binary, vendored dependencies, strictest warnings

R9 checks:

- `Dockerfile.build` exists and every base image is pinned by digest;
- existing projects under `dependencies/` are git submodules listed in
  `.gitmodules`;
- other vendored source under `vendor/` has a `VENDOR.md` with its URL, version
  and sha256 (package-manager vendor output is exempt);
- the build does not fetch from the network;
- language-specific vendoring is configured (`Cargo.lock` and
  `.cargo/config.toml`, `go mod vendor`, `build.zig.zon` paths, `cabal.project`,
  `nuget.config`);
- the required strict warning settings are present;
- the build log has no warnings;
- the binary is a static `linux/amd64` ELF with no `PT_INTERP` and no
  `DT_NEEDED` entries.

## Coverage by language

| Rule | C | C++ | Rust | Zig | Go | Java | C# | Kotlin | Haskell | Cython |
|---|---|---|---|---|---|---|---|---|---|---|
| R3 allocation file | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes |
| R9 build/vendoring/warnings | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes |

There are no rule exemptions. R3 applies to every language; the runtime's own
internal allocation is outside the source rule, but every explicit allocation
must be in the allocation file.

## Required warning settings (R9)

| Language | Setting the checker looks for |
|---|---|
| C | The checker compiles with `-std=c17` and: `-Wall -Wextra -Wpedantic -Werror -Wconversion -Wsign-conversion -Wshadow -Wcast-qual -Wcast-align=strict -Wformat=2 -Wundef -Wvla -Wdouble-promotion -Wnull-dereference -Wimplicit-fallthrough -Wswitch-enum -Wunused -Wuninitialized -Wpointer-arith -Wwrite-strings -Wstack-usage=262144 -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition`. Your code must compile cleanly with them. |
| C++ | The same with `-std=c++20`, plus `-Wold-style-cast -Wnon-virtual-dtor -Woverloaded-virtual -fno-exceptions -fno-rtti`, minus the C-only flags. |
| Rust | `warnings`, `unused_results` denied, `unsafe_code` forbidden, `clippy::pedantic` denied (in `[lints]`, crate attributes, or `-D` flags) |
| Zig | none needed: the compiler has no warnings, only errors |
| Go | `go vet` must be clean (the build log is scanned) |
| Java | `javac -Xlint:all -Werror` |
| C# | `<TreatWarningsAsErrors>true`, `<AnalysisLevel>latest-all`, `<Nullable>enable` |
| Kotlin | `-Werror -Wextra` |
| Haskell | `-Wall -Wcompat -Werror -Wincomplete-uni-patterns -Wincomplete-record-updates -Wredundant-constraints` |
| Cython | directives `warn.unused`, `warn.unused_arg`, `warn.maybe_uninitialized`, `warn.unused_result` set to True, and `Options.warning_errors = True` |

For every language the build log is also scanned for warning lines.

## Tests

`tests/run_tests.py` runs the checker over a compliant and a non-compliant
project and asserts the expected findings. The fixtures cover R3 and R9.

## Limits

The checker is lexical for most languages and errs towards strictness. It does
not measure runtime memory; the 4 GiB limit is enforced by the benchmark
cgroup. It cannot see an allocation hidden behind a macro, a dynamic library
call, or a constructor form that is not in the language's allocation list. It
also cannot prove that the allocation file is the only place a program allocates
at runtime; the source check is the contract, and the sandbox is the backstop.
Report false positives as described in `RULES.md`.
