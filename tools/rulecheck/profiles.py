"""Per-language rule profiles for rulecheck.

Every language goes through the same pipeline: sanitise (blank comments and
string contents, keep line numbers), tokenise with Cobra, then run the rule
engine with the settings below. Fields that are None mean the sub-check does
not apply to that language; the coverage table in README.md lists them.
"""

BRACE = "brace"   # Bodies delimited by { }.
INDENT = "indent"  # Bodies delimited by indentation (Cython, Nim).
TOPLEVEL = "toplevel"  # Bodies are top-level equations (Haskell, OCaml).

PROFILES = {
    "c": {
        "exts": [".c", ".h"], "cobra_flags": [], "layout": BRACE,
        "alloc_files": ["alloc.c", "alloc.h"],
        "comments": [("//", None), ("/*", "*/")], "strings": ['"', "'"],
        "fn_style": "c",
        "assert_re": r"^(assert|ASSERT|ASSERT_\w+|assert_\w+)$", "assert_bang": False,
        "cond_kw": ["if", "switch"],
        "alloc": ["malloc", "calloc", "realloc", "reallocarray", "free", "aligned_alloc",
                  "posix_memalign", "memalign", "valloc", "pvalloc", "strdup", "strndup",
                  "asprintf", "vasprintf", "getline", "getdelim", "open_memstream",
                  "mmap", "mmap64", "munmap", "mremap", "brk", "sbrk", "alloca",
                  "__builtin_alloca"],
        "alloc_kw": [],
        "jump": ["goto", "setjmp", "longjmp", "sigsetjmp", "siglongjmp", "_setjmp",
                 "_longjmp", "__builtin_setjmp", "__builtin_longjmp"],
        "fnvalue_tokens": [], "double_deref": ["* *"],
        "discard_check": "lexical", "void_cast": True,
        "toplevel_mut": "c",
        "formatter": ["clang-format", "-i", "--style=file:{cfg}/clang-format.yaml"],
        "warn_flags": None, "warn_re": r"warning:",
    },
}

# C++ shares the C engine with extra allocation and indirection constructs.
PROFILES["cpp"] = dict(PROFILES["c"])
PROFILES["cpp"].update({
    "exts": [".cc", ".cpp", ".cxx", ".hpp", ".hh", ".h"], "cobra_flags": ["-C++"],
    "alloc_files": ["alloc.cpp", "alloc.hpp"],
    "alloc": PROFILES["c"]["alloc"] + ["make_unique", "make_shared", "push_back",
                                         "emplace_back", "emplace", "insert", "resize",
                                         "reserve", "append", "to_string"],
    "alloc_kw": ["new", "delete"],
    "jump": PROFILES["c"]["jump"] + ["throw", "try", "co_await", "co_yield"],
    "fnvalue_tokens": ["virtual", "function"],  # std::function and virtual dispatch.
    "lambda": "cpp",
})

PROFILES["rust"] = {
    "exts": [".rs"], "cobra_flags": [], "layout": BRACE,
    "alloc_files": ["alloc.rs"],
    "comments": [("//", None), ("/*", "*/")], "strings": ['"'],
    "fn_style": "kw", "fn_kw": ["fn"],
    "assert_re": r"^(assert|debug_assert|assert_eq|assert_ne|debug_assert_eq|"
                 r"debug_assert_ne|ensure|assert_\w+)$", "assert_bang": True,
    "cond_kw": ["if", "match"],
    "alloc": ["new", "with_capacity", "from", "to_string", "to_owned", "to_vec",
              "collect", "push", "push_str", "insert", "extend", "reserve", "clone",
              "into_boxed_slice", "format", "vec", "concat", "join", "repeat"],
    "alloc_qualified": True,  # Only flag "new"/"from" when called as Type::new(.
    "alloc_kw": [], "jump": [],
    "fnvalue_tokens": ["dyn", "impl"], "double_deref": ["* *"], "lambda": "rust",
    "discard_check": "compiler", "void_cast": False, "toplevel_mut": "rust",
    "formatter": None,
    "warn_flags": ["-D warnings", "-D clippy::pedantic", "-D unused_results",
                   "-F unsafe_code"],
    "warn_re": r"^warning",
}

PROFILES["zig"] = {
    "exts": [".zig"], "cobra_flags": [], "layout": BRACE,
    "alloc_files": ["alloc.zig"],
    "comments": [("//", None)], "strings": ['"', "'"], "zig_multiline": True,
    "fn_style": "kw", "fn_kw": ["fn"],
    "assert_re": r"^(assert|assert_\w+)$", "assert_bang": False,
    "cond_kw": ["if", "switch"],
    "alloc": ["alloc", "create", "realloc", "dupe", "dupeZ", "allocPrint", "append",
              "appendSlice", "ensureTotalCapacity", "ensureUnusedCapacity", "free",
              "destroy", "resize", "alignedAlloc"],
    "alloc_kw": [], "jump": [],
    "fnvalue_tokens": [], "double_deref": ["* *", ". * . *"], "lambda": None,
    "discard_check": "compiler", "void_cast": False, "toplevel_mut": "zig",
    "formatter": None, "warn_flags": [], "warn_re": r"warning:",
}

PROFILES["go"] = {
    "exts": [".go"], "cobra_flags": [], "layout": BRACE,
    "alloc_files": ["alloc.go"],
    "comments": [("//", None), ("/*", "*/")], "strings": ['"', "'", "`"],
    "fn_style": "kw", "fn_kw": ["func"],
    "assert_re": r"^(assert|Assert|assert\w+|Assert\w+|invariant|Invariant)$",
    "assert_bang": False, "cond_kw": ["if", "switch", "select"],
    "alloc": ["make", "new", "append"], "alloc_kw": [], "alloc_composite": True,
    "jump": ["goto"],
    "fnvalue_tokens": [], "double_deref": ["* *"], "lambda": "go",
    "discard_check": "project", "void_cast": False, "toplevel_mut": "go",
    "formatter": None, "warn_flags": [], "warn_re": r"\.go:\d+:\d+:",
}


PROFILES["cython"] = {
    "exts": [".pyx", ".pxd"], "cobra_flags": ["-Python"], "layout": INDENT,
    "alloc_files": ["alloc.pyx", "alloc.pxd"],
    "comments": [("#", None)], "strings": ['"', "'"],
    "fn_style": "indent", "fn_kw": ["def", "cdef", "cpdef"],
    "assert_re": r"^(assert|assert_\w+)$", "assert_bang": False,
    "cond_kw": ["if", "elif"],
    "alloc": ["malloc", "calloc", "realloc", "free", "PyMem_Malloc", "PyMem_Realloc",
              "PyMem_Free", "PyMem_RawMalloc", "PyMem_RawFree", "list", "dict", "set",
              "bytearray", "append", "extend"],
    "alloc_kw": [], "jump": [],
    "fnvalue_tokens": ["lambda"], "double_deref": ["* *"], "lambda": None,
    "discard_check": "lexical", "void_cast": False, "toplevel_mut": "indent",
    "formatter": None,
    "warn_flags": ["warn.unused=True", "warn.unused_arg=True",
                   "warn.maybe_uninitialized=True", "warn.unused_result=True",
                   "warning_errors"],
    "warn_re": r"warning:",
}


PROFILES["haskell"] = {
    "exts": [".hs"], "cobra_flags": [], "layout": TOPLEVEL,
    "alloc_files": ["Alloc.hs"],
    "comments": [("{-", "-}"), ("--", None)], "strings": ['"'], "primes": True,
    "fn_style": "toplevel",
    "assert_re": r"^(assert|assert\w+)$", "assert_bang": False,
    "cond_kw": ["if", "when", "unless", "|", "case"],
    "alloc": ["newIORef", "newMVar", "newArray", "newByteArray", "mallocBytes",
              "mallocForeignPtrBytes", "new", "replicate", "fromList", "pack",
              ],
    "banned": ["unsafePerformIO", "unsafeDupablePerformIO", "unsafeCoerce"],
    "alloc_kw": [], "jump": [],
    "fnvalue_tokens": ["\\"], "double_deref": ["IORef ( IORef"], "lambda": None,
    "discard_check": "compiler", "void_cast": False, "toplevel_mut": "haskell",
    "formatter": None,
    "warn_flags": ["-Wall", "-Wcompat", "-Werror", "-Wincomplete-uni-patterns",
                   "-Wincomplete-record-updates", "-Wredundant-constraints"],
    "warn_re": r"warning:",
}


PROFILES["java"] = {
    "exts": [".java"], "cobra_flags": ["-Java"], "layout": BRACE, "gc": True,
    "alloc_files": ["Alloc.java"],
    "comments": [("//", None), ("/*", "*/")], "strings": ['"', "'"], "text_blocks": True,
    "fn_style": "c",
    "assert_re": r"^(assert|requireNonNull|checkArgument|checkState|checkNotNull|"
                 r"assert\w+)$", "assert_bang": False,
    "cond_kw": ["if", "switch"],
    "alloc": ["StringBuilder", "ArrayList", "HashMap", "HashSet"],
    "alloc_kw": ["new"], "jump": [],
    "fnvalue_tokens": [], "double_deref": [], "lambda": None,
    "discard_check": "project", "void_cast": False, "toplevel_mut": "java",
    "formatter": None,
    "warn_flags": ["-Xlint:all", "-Werror"], "warn_re": r"warning:",
}

PROFILES["csharp"] = {
    "exts": [".cs"], "cobra_flags": [], "layout": BRACE, "gc": True,
    "alloc_files": ["Alloc.cs"],
    "comments": [("//", None), ("/*", "*/")], "strings": ['"', "'"], "verbatim_at": True,
    "fn_style": "c",
    "assert_re": r"^(Assert|ThrowIfNull|ThrowIfNullOrEmpty|ThrowIfNegative|"
                 r"ThrowIfNegativeOrZero|ThrowIfGreaterThan|ThrowIfLessThan|Assert\w+)$",
    "assert_bang": False, "cond_kw": ["if", "switch"],
    "alloc": ["List", "Dictionary", "HashSet", "StringBuilder", "Array"],
    "alloc_kw": ["new", "stackalloc"], "jump": ["goto"],
    "fnvalue_tokens": [], "double_deref": [], "lambda": None,
    "discard_check": "project", "void_cast": False, "toplevel_mut": "csharp",
    "formatter": None,
    "warn_flags": ["TreatWarningsAsErrors", "AnalysisLevel", "Nullable"],
    "warn_re": r"warning [A-Z]+\d+",
}

PROFILES["kotlin"] = {
    "exts": [".kt"], "cobra_flags": [], "layout": BRACE, "gc": True,
    "alloc_files": ["Alloc.kt"],
    "comments": [("//", None), ("/*", "*/")], "strings": ['"', "'"], "text_blocks": True,
    "fn_style": "kw", "fn_kw": ["fun"],
    "assert_re": r"^(assert|require|check|requireNotNull|checkNotNull|assert\w+)$",
    "assert_bang": False, "cond_kw": ["if", "when"],
    "alloc": ["arrayOf", "listOf", "mutableListOf", "mutableMapOf", "mutableSetOf",
              "IntArray", "LongArray", "ByteArray", "CharArray", "StringBuilder",
              "Pair", "Triple"],
    "alloc_kw": [], "jump": [],
    "fnvalue_tokens": [], "double_deref": [], "lambda": None,
    "discard_check": "project", "void_cast": False, "toplevel_mut": "kotlin",
    "formatter": None,
    "warn_flags": ["-Werror", "-Wextra"], "warn_re": r"^w: ",
}

# There are no rule exemptions. R3 applies to every language: the runtime's
# internal allocation is outside the source rule, but every explicit allocation
# must be in the allocation file. R9 and R10 also apply to every language.
for _lang in PROFILES:
    PROFILES[_lang]["exempt"] = {}

INFINITE_HINT = {
    "cython": "while True:",
    "c": "for (;;) / while (1)", "cpp": "for (;;) / while (true)",
    "rust": "loop { }", "zig": "while (true)", "go": "for { }",
    "haskell": "forever", "java": "for (;;)", "csharp": "for (;;)",
    "kotlin": "while (true)",
}
