#!/usr/bin/env python3
"""rulecheck: static checker for the hackathon development rules R3, R9 and R10.

Pipeline for every language:
  1. Sanitise each source file (blank comments and string contents, keep
     line numbers) so that Cobra's C-like lexer can tokenise it.
  2. Tokenise with Cobra (cobra -tok), using -C++, -Java or -Python where
     Cobra has a dedicated lexer.
  3. Run the rule engine over the token stream, configured by profiles.py.
  4. For C and C++, additionally run Cobra pattern queries (rules/patterns.json),
     Cobra's scope_check, and a GCC call-graph pass for precise recursion,
     indirect-call, allocation and stack analysis.
  5. Check build hygiene (vendoring, warning flags) and, if given, the binary.

Exit status: 0 when no rule fails, 1 when any rule fails, 2 on usage or tool
errors. Rules marked EXEMPT do not apply to the configured language.
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from profiles import PROFILES  # noqa: E402

RULES = {
    "R3": "All memory allocation in one file; at most 4 GiB",
    "R9": "Static binary, vendored dependencies, all warnings as errors",
    "R10": "Every line of submitted code is understood by its author",
}

EXCLUDED_DIRS = {"dependencies", "vendor", "deps", "third_party", "tests", "test", "build", "target",
                 ".git", "node_modules", "bin", "obj", ".zig-cache", "zig-out",
                 "dist-newstyle", ".gradle"}
RELOPS = {"<", "<=", ">", ">="}
MUTATORS = {"++", "--", "+=", "-=", "*=", "/=", "<<=", ">>=", "|=", "&=", "^=", "%="}
CONSTANT_TRUTHS = {"1", "0", "true", "false", "True", "False", "TRUE", "FALSE",
                   "nil", "null", "NULL", "otherwise"}
C_KEYWORDS = {"if", "for", "while", "switch", "catch", "return", "sizeof", "typeof",
              "alignof", "_Alignof", "decltype", "using", "lock", "foreach", "fixed",
              "synchronized", "new", "else", "do", "case", "throw", "try", "assert",
              "static_assert", "_Static_assert", "defined", "__attribute__", "when",
              "nameof", "default", "checked", "unchecked", "await"}
C_VOID_LIBC = {"free", "exit", "_exit", "_Exit", "abort", "perror", "bzero",
               "explicit_bzero", "qsort", "srand", "rewind", "setbuf", "clearerr",
               "freeaddrinfo", "va_start", "va_end", "va_copy", "assert", "static_assert",
               "__builtin_unreachable", "__builtin_prefetch", "__builtin_trap",
               "pthread_exit", "longjmp", "siglongjmp", "FD_ZERO", "FD_SET", "FD_CLR",
               "CPU_ZERO", "CPU_SET", "CPU_CLR"}
NETWORK_FETCH = [r"\bcurl\b", r"\bwget\b", r"git\s+clone", r"FetchContent_Declare",
                 r"ExternalProject_Add", r"\bgo\s+get\b", r"cargo\s+install",
                 r"\bnpm\s+(install|i)\b", r"apt(-get)?\s+install", r"pip3?\s+install(?!.*--no-index)",
                 r"mavenCentral\(\)", r"\bgoogle\(\)", r"gradlePluginPortal\(\)",
                 r"jcenter\(\)", r"source-repository-package"]
BUILD_FILES = ["Dockerfile.build", "Makefile", "makefile", "GNUmakefile", "CMakeLists.txt", "meson.build",
               "build.sh", "build.zig", "build.zig.zon", "Cargo.toml", ".cargo/config.toml",
               "go.mod", "pom.xml", "build.gradle", "build.gradle.kts", "settings.gradle",
               "settings.gradle.kts", "Directory.Build.props", "nuget.config", "NuGet.Config",
               "cabal.project", "stack.yaml", "setup.py", "pyproject.toml", "setup.cfg"]

# Rule R9 warning flags: each label lists the accepted spellings.
WARN_FLAG_FORMS = {
    "-D warnings": [r"-D\s*warnings", r"deny\(\s*warnings", r"warnings\s*=\s*\"deny\""],
    "-D clippy::pedantic": [r"-D\s*clippy::pedantic", r"deny\([^)]*clippy::pedantic",
                            r"pedantic\s*=\s*\{?[^\n]*deny"],
    "-D unused_results": [r"-D\s*unused[_-]results", r"deny\([^)]*unused_results",
                          r"unused_results\s*=\s*\"deny\""],
    "-F unsafe_code": [r"-F\s*unsafe[_-]code", r"forbid\(\s*unsafe_code",
                       r"unsafe_code\s*=\s*\"forbid\""],
    "TreatWarningsAsErrors": [r"<TreatWarningsAsErrors>\s*true", r"-warnaserror",
                              r"TreatWarningsAsErrors=true"],
    "AnalysisLevel": [r"<AnalysisLevel>\s*latest-all", r"<AnalysisMode>\s*All"],
    "Nullable": [r"<Nullable>\s*enable"],
    "warn.unused=True": [r"warn\.unused\W+True"],
    "warn.unused_arg=True": [r"warn\.unused_arg\W+True"],
    "warn.maybe_uninitialized=True": [r"warn\.maybe_uninitialized\W+True"],
    "warn.unused_result=True": [r"warn\.unused_result\W+True"],
    "warning_errors": [r"warning_errors\s*=\s*True", r"--warning-errors", r"-Werror"],
}

C_WARNINGS = ["-Wall", "-Wextra", "-Wpedantic", "-Werror", "-Wconversion", "-Wsign-conversion",
              "-Wshadow", "-Wcast-qual", "-Wcast-align=strict", "-Wformat=2", "-Wundef",
              "-Wvla", "-Wdouble-promotion", "-Wnull-dereference", "-Wimplicit-fallthrough",
              "-Wswitch-enum", "-Wunused", "-Wuninitialized", "-Wpointer-arith",
              "-Wwrite-strings", "-Wstack-usage=262144"]
C_ONLY_WARNINGS = ["-Wstrict-prototypes", "-Wmissing-prototypes", "-Wold-style-definition"]
CPP_ONLY_WARNINGS = ["-Wold-style-cast", "-Wnon-virtual-dtor", "-Woverloaded-virtual",
                     "-fno-exceptions", "-fno-rtti"]


@dataclass
class Tok:
    kind: str
    text: str
    line: int


@dataclass
class Func:
    name: str
    file: str
    line: int          # First line of the definition (signature).
    end_line: int      # Line of the closing brace or last body line.
    body: tuple        # (first, last) token indices into the file's token list.
    params: list
    is_void: bool
    has_block: bool = True


@dataclass
class Finding:
    rule: str
    check: str
    file: str
    line: int
    message: str


@dataclass
class Unit:
    path: str          # Path relative to the project root.
    toks: list
    lines: list        # Sanitised source lines.
    funcs: list = field(default_factory=list)
    macros: dict = field(default_factory=dict)


# ----------------------------------------------------------------------------
# Sanitiser: blank comments and literal contents so a C-like lexer copes.
# ----------------------------------------------------------------------------

def sanitise(text, prof):
    """Return text with comments blanked and string contents replaced by x.

    Newlines are preserved so every token keeps its original line number.
    """
    comments = prof["comments"]
    quotes = prof["strings"]
    out = []
    i = 0
    n = len(text)
    lang_rust = prof is PROFILES["rust"]
    primes = prof.get("primes", False)
    while i < n:
        c = text[i]
        matched = False
        for open_s, close_s in comments:
            if text.startswith(open_s, i):
                end = text.find("\n", i) if close_s is None else text.find(close_s, i + len(open_s))
                if end < 0:
                    end = n
                elif close_s is not None:
                    end += len(close_s)
                out.append(re.sub(r"[^\n]", " ", text[i:end]))
                i = end
                matched = True
                break
        if matched:
            continue
        if prof.get("zig_multiline") and text.startswith("\\\\", i):
            end = text.find("\n", i)
            end = n if end < 0 else end
            out.append('""' + " " * (end - i - 2))
            i = end
            continue
        if prof.get("text_blocks") and text.startswith('"""', i):
            end = text.find('"""', i + 3)
            end = n if end < 0 else end + 3
            out.append('"' + re.sub(r"[^\n]", "x", text[i + 1:end - 1]) + '"')
            i = end
            continue
        if prof.get("verbatim_at") and text.startswith('@"', i):
            j = i + 2
            while j < n and not (text[j] == '"' and text[j + 1:j + 2] != '"'):
                j += 2 if text.startswith('""', j) else 1
            out.append(' "' + re.sub(r"[^\n]", "x", text[i + 2:j]) + '"')
            i = j + 1
            continue
        if lang_rust and c == "r" and re.match(r'r#*"', text[i:i + 8]) and \
                (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            hashes = re.match(r'r(#*)"', text[i:]).group(1)
            close = '"' + hashes
            end = text.find(close, i + 2 + len(hashes))
            end = n if end < 0 else end + len(close)
            out.append('"' + re.sub(r"[^\n]", "x", text[i + 1:end - 1])[:max(0, end - i - 2)] + '"')
            i = end
            continue
        if lang_rust and c == "#" and text[i + 1:i + 3] in ("[", "![") or \
                (lang_rust and c == "#" and text[i + 1:i + 2] == "["):
            depth = 0
            j = i
            while j < n:
                if text[j] == "[":
                    depth += 1
                elif text[j] == "]":
                    depth -= 1
                    if depth == 0:
                        break
                j += 1
            out.append(re.sub(r"[^\n]", " ", text[i:j + 1]))
            i = j + 1
            continue
        if c == "'" and (lang_rust or primes):
            lit = re.match(r"'(\\u\{[0-9a-fA-F]+\}|\\.|[^\\'\n])'", text[i:])
            prev_ident = i > 0 and (text[i - 1].isalnum() or text[i - 1] == "_")
            if primes and prev_ident:
                out.append("_")      # Haskell primes: x' becomes x_.
                i += 1
                continue
            if lit is None:
                out.append("_")      # Rust lifetime or label: 'a becomes _a.
                i += 1
                continue
        if c in quotes:
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" and c != "`" else 1
            if c == "`":
                while j < n and text[j] != "`":
                    j += 1
            body = re.sub(r"[^\n]", "x", text[i + 1:min(j, n)])
            q = '"' if c == "`" else c
            out.append(q + body + q)
            i = j + 1
            continue
        if prof is PROFILES["csharp"] and c == "#" and (i == 0 or text[i - 1] == "\n"):
            end = text.find("\n", i)
            end = n if end < 0 else end
            out.append(" " * (end - i))
            i = end
            continue
        out.append(c)
        i += 1
    return "".join(out)


# ----------------------------------------------------------------------------
# Cobra front end.
# ----------------------------------------------------------------------------

class Cobra:
    def __init__(self, exe, rules_dir):
        self.exe = exe
        self.env = dict(os.environ)
        if rules_dir:
            self.env["C_BASE"] = str(rules_dir)
        self.scope_check = shutil.which("scope_check") or \
            (str(Path(exe).parent / "scope_check") if (Path(exe).parent / "scope_check").exists() else None)
        if self.scope_check is None:
            cand = Path(exe).resolve().parent.parent / "src_app" / "scope_check"
            self.scope_check = str(cand) if cand.exists() else None

    def run(self, args, cwd):
        res = subprocess.run([self.exe] + args, cwd=cwd, env=self.env,
                             capture_output=True, text=True, errors="replace")
        return res.stdout

    def tokens(self, files, flags, cwd):
        """Return {file: [Tok]} for the given files, tokenised by Cobra."""
        out = self.run(["-tok"] + flags + files, cwd)
        result = {f: [] for f in files}
        cur = None
        line = 0
        for raw in out.splitlines():
            parts = raw.split("\t", 2)
            if parts[0] == "line" and len(parts) == 3:
                line = int(parts[1])
                cur = result.setdefault(parts[2], [])
                continue
            if cur is None:
                continue
            if len(parts) == 3:
                kind, text = parts[0], parts[2]
            else:
                kind, text = "punct", raw.strip()
            if kind == "cmnt" or text == "":
                continue
            cur.append(Tok(kind, text, line))
        return result

    def patterns(self, pe, files, flags, cwd):
        out = self.run(["-json", "-quiet"] + flags + ["-pe", pe] + files, cwd)
        start = out.find("[")
        if start < 0:
            return []
        try:
            return json.loads(out[start:])
        except json.JSONDecodeError:
            return []

    def scope(self, files, cwd):
        if not self.scope_check:
            return None
        res = subprocess.run([self.scope_check, "-json", "-N1"] + files, cwd=cwd, env=self.env,
                             capture_output=True, text=True, errors="replace")
        text = res.stdout.strip()
        if not text:
            return []
        try:
            return json.loads("[" + text.strip().strip(",") + "]") if not text.startswith("[") \
                else json.loads(text)
        except json.JSONDecodeError:
            return []


# ----------------------------------------------------------------------------
# Token helpers.
# ----------------------------------------------------------------------------

def match_close(toks, i, open_t="(", close_t=")"):
    """Index of the token closing the bracket at toks[i], or len(toks) - 1."""
    depth = 0
    for j in range(i, len(toks)):
        if toks[j].text == open_t:
            depth += 1
        elif toks[j].text == close_t:
            depth -= 1
            if depth == 0:
                return j
    return len(toks) - 1


def is_ident(t):
    return t.kind in ("ident", "type", "qualifier", "key", "storage") and \
        re.match(r"^[A-Za-z_]\w*$", t.text) is not None


def strip_directives(toks, lang):
    """Split C/C++ preprocessor directives from code tokens; return (code, macros)."""
    if lang not in ("c", "cpp"):
        return [t for t in toks if t.kind != "cpp"], {}
    code, macros = [], {}
    i = 0
    while i < len(toks):
        t = toks[i]
        if t.kind == "cpp" and t.text.startswith("#"):
            j = i + 1
            while j < len(toks) and not (toks[j].kind == "cpp" and toks[j].text in ("EOL", "EOF")):
                j += 1
            body = toks[i + 1:j]
            if t.text == "#define" and body:
                macros[body[0].text] = (t.line, body[1:])
            i = j + 1
            continue
        if t.kind == "cpp":
            i += 1
            continue
        code.append(t)
        i += 1
    return code, macros


def stmt_start(toks, i):
    return i == 0 or toks[i - 1].text in (";", "{", "}", "else", ":")


def line_first_last(toks):
    """Map line -> (first token index, last token index)."""
    m = {}
    for idx, t in enumerate(toks):
        a, b = m.get(t.line, (idx, idx))
        m[t.line] = (min(a, idx), max(b, idx))
    return m


# ----------------------------------------------------------------------------
# Function discovery.
# ----------------------------------------------------------------------------

def find_funcs_c(toks, unit, prof):
    funcs = []
    i = 0
    n = len(toks)
    while i < n:
        t = toks[i]
        if t.text == "(" and i > 0 and is_ident(toks[i - 1]) and toks[i - 1].text not in C_KEYWORDS \
                and (i < 2 or toks[i - 2].text not in (".", "->", "new", "=", "return", ",")):
            close = match_close(toks, i)
            k = close + 1
            while k < n and k < close + 60 and toks[k].text not in ("{", ";", "=", ")", "}"):
                if toks[k].text == "(":
                    k = match_close(toks, k)
                k += 1
            if k < n and toks[k].text == "{":
                end = match_close(toks, k, "{", "}")
                name = toks[i - 1].text
                head = []
                b = i - 2
                while b >= 0 and toks[b].text not in (";", "}", "{", ")") and toks[b].kind != "cpp":
                    head.append(toks[b].text)
                    b -= 1
                is_void = "void" in head and "*" not in head
                if prof is PROFILES["java"] or prof is PROFILES["csharp"]:
                    is_void = "void" in head
                funcs.append(Func(name, unit.path, toks[b + 1].line if b + 1 < i else toks[i - 1].line,
                                  toks[end].line, (k, end), params_c(toks[i + 1:close]), is_void))
                i = end + 1
                continue
            i = close + 1
            continue
        i += 1
    return funcs


def params_c(ptoks):
    params, cur, depth = [], [], 0
    for t in ptoks + [Tok("punct", ",", 0)]:
        if t.text in ("(", "[", "<"):
            depth += 1
        elif t.text in (")", "]", ">"):
            depth -= 1
        if t.text == "," and depth <= 0:
            idents = [x.text for x in cur if is_ident(x) and x.text not in
                      ("const", "volatile", "struct", "enum", "union", "unsigned", "signed",
                       "restrict", "final", "ref", "out", "in", "params", "this", "void")]
            names = [x for x in idents]
            if names and not (len(cur) == 1 and cur[0].text == "void"):
                eq = [k for k, x in enumerate(cur) if x.text == "="]
                seg = cur[:eq[0]] if eq else cur
                seg_idents = [x.text for x in seg if is_ident(x)]
                if len(seg_idents) >= 2 or (seg_idents and len(seg) > 1):
                    params.append(seg_idents[-1])
            cur = []
            continue
        cur.append(t)
    return [p for p in params if p not in ("void", "...")]


def find_funcs_kw(toks, unit, prof):
    funcs = []
    kws = set(prof["fn_kw"])
    i = 0
    n = len(toks)
    while i < n:
        t = toks[i]
        if t.text in kws and i + 1 < n:
            j = i + 1
            if prof is PROFILES["go"] and toks[j].text == "(":
                j = match_close(toks, j) + 1           # Skip the method receiver.
            k = j
            while k < n and toks[k].text != "(" and toks[k].text not in ("{", ";", "="):
                k += 1
            if k >= n or toks[k].text != "(" or k == i + 1 or not is_ident(toks[k - 1]):
                i += 1                                  # Anonymous function or type.
                continue
            name = toks[k - 1].text
            close = match_close(toks, k)
            m = close + 1
            depth = 0
            while m < n:
                tx = toks[m].text
                if tx in ("(", "[", "<"):
                    depth += 1
                elif tx in (")", "]", ">"):
                    depth -= 1
                elif depth <= 0 and tx in ("{", ";", "=", "}"):
                    break
                m += 1
            ret = [x.text for x in toks[close + 1:m]]
            is_void = not ret or ret in (["->", "(", ")"], [":", "Unit"], ["void"], ["!", "void"])
            if m < n and toks[m].text == "{":
                end = match_close(toks, m, "{", "}")
                funcs.append(Func(name, unit.path, t.line, toks[end].line, (m, end),
                                  params_named(toks[k + 1:close], prof), is_void))
                i = end + 1
                continue
            if m < n and toks[m].text == "=" and prof is PROFILES["kotlin"]:
                last = m
                while last + 1 < n and toks[last + 1].line == toks[m].line:
                    last += 1
                funcs.append(Func(name, unit.path, t.line, toks[last].line, (m, last),
                                  params_named(toks[k + 1:close], prof), False, False))
                i = last + 1
                continue
            i = m + 1
            continue
        i += 1
    return funcs


def params_named(ptoks, prof):
    """Parameter names for `name: Type` languages and Go's `name Type`."""
    params, cur, depth = [], [], 0
    go = prof is PROFILES["go"]
    for t in ptoks + [Tok("punct", ",", 0)]:
        if t.text in ("(", "[", "<", "{"):
            depth += 1
        elif t.text in (")", "]", ">", "}"):
            depth -= 1
        if t.text == "," and depth <= 0:
            texts = [x.text for x in cur]
            if go:
                if cur and is_ident(cur[0]):
                    params.append(cur[0].text)
            elif ":" in texts:
                before = [x for x in cur[:texts.index(":")] if is_ident(x)]
                if before:
                    params.append(before[-1].text)
            cur = []
            continue
        cur.append(t)
    return [p for p in params if p not in ("self", "_", "mut", "this")]


def find_funcs_indent(toks, unit, prof):
    funcs = []
    lines = unit.lines
    by_line = line_first_last(toks)
    kws = prof["fn_kw"]
    pat = re.compile(r"^(\s*)(?:%s)\b[^(=]*?\b([A-Za-z_]\w*)\s*\*?\s*\(" % "|".join(kws))
    for idx, src in enumerate(lines):
        m = pat.match(src)
        if not m:
            continue
        head_end = idx
        while head_end < len(lines) and not lines[head_end].rstrip().endswith(":") and \
                not lines[head_end].rstrip().endswith("="):
            head_end += 1
            if head_end - idx > 10:
                break
        if head_end >= len(lines) or head_end - idx > 10:
            continue
        indent = len(m.group(1))
        end = head_end
        for j in range(head_end + 1, len(lines)):
            if lines[j].strip() == "":
                continue
            if len(lines[j]) - len(lines[j].lstrip()) <= indent:
                break
            end = j
        if end == head_end:
            continue
        lo = by_line.get(head_end + 2, by_line.get(head_end + 1))
        first = None
        last = None
        for ln in range(head_end + 2, end + 2):
            if ln in by_line:
                first = by_line[ln][0] if first is None else first
                last = by_line[ln][1]
        if first is None or lo is None:
            continue
        head = " ".join(lines[idx:head_end + 1])
        pstart = head.find("(")
        pend = head.rfind(")")
        ptext = head[pstart + 1:pend] if pend > pstart else ""
        params = []
        for part in ptext.split(","):
            words = re.findall(r"[A-Za-z_]\w*", part.split("=")[0].split(":")[0])
            if words and words[-1] not in ("self", "cls", "void"):
                params.append(words[-1] if prof is PROFILES["cython"] else words[0])
        ret_void = re.search(r"\b(cdef|cpdef)\s+(inline\s+)?void\b", head) is not None or \
            re.match(r"^\s*def\b", head) is not None
        funcs.append(Func(m.group(2), unit.path, idx + 1, end + 1, (first, last), params, ret_void))
    return funcs


HS_RESERVED = {"module", "import", "data", "type", "newtype", "class", "instance", "where",
               "deriving", "infix", "infixl", "infixr", "default", "foreign", "let", "in"}


def find_funcs_toplevel(toks, unit, prof):
    funcs = []
    lines = unit.lines
    by_line = line_first_last(toks)
    heads = []
    for idx, src in enumerate(lines):
        m = re.match(r"^([a-z_]\w*)\b(.*)$", src)
        if not m or m.group(1) in HS_RESERVED or src.strip() == "":
            if src and not src[0].isspace() and src.strip():
                heads.append((idx, None, None))
            continue
        rest = m.group(2)
        if rest.lstrip().startswith("::"):
            heads.append((idx, None, None))
            continue
        heads.append((idx, m.group(1), rest))
    groups = []
    for k, (idx, name, rest) in enumerate(heads):
        nxt = heads[k + 1][0] if k + 1 < len(heads) else len(lines)
        if name is None:
            continue
        if groups and groups[-1][0] == name and groups[-1][2] == idx:
            groups[-1][2] = nxt
            continue
        args = re.split(r"[=|]", rest, maxsplit=1)[0]
        params = [a for a in re.findall(r"\b([a-z_]\w*)\b", args) if a != "_"]
        groups.append([name, idx, nxt, params])
    for name, start, stop, params in groups:
        end = stop - 1
        while end > start and lines[end].strip() == "":
            end -= 1
        first = last = None
        for ln in range(start + 1, end + 2):
            if ln in by_line:
                lo, hi = by_line[ln]
                if ln == start + 1:
                    eq = [q for q in range(lo, hi + 1) if toks[q].text in ("=", "|")]
                    lo = eq[0] + 1 if eq else hi + 1
                if lo <= hi:
                    first = lo if first is None else first
                    last = hi
        if first is None:
            continue
        funcs.append(Func(name, unit.path, start + 1, end + 1, (first, last), params, False))
    return funcs


def discover(units, prof):
    style = prof["fn_style"]
    for u in units:
        if style == "c":
            u.funcs = find_funcs_c(u.toks, u, prof)
        elif style == "kw":
            u.funcs = find_funcs_kw(u.toks, u, prof)
        elif style == "indent":
            u.funcs = find_funcs_indent(u.toks, u, prof)
        else:
            u.funcs = find_funcs_toplevel(u.toks, u, prof)


# ----------------------------------------------------------------------------
# Region helpers: assertion arguments and condition expressions.
# ----------------------------------------------------------------------------

def assert_regions(toks, lo, hi, prof):
    """Yield (name_index, first, last) for every assertion inside toks[lo..hi]."""
    rx = re.compile(prof["assert_re"])
    for i in range(lo, hi + 1):
        t = toks[i]
        if not is_ident(t) or not rx.match(t.text) or t.text in ("static_assert", "_Static_assert"):
            continue
        j = i + 1
        if prof["assert_bang"] and j <= hi and toks[j].text == "!":
            j += 1
        if t.text == "guard":
            continue
        if j <= hi and toks[j].text == "(":
            yield i, j + 1, match_close(toks, j) - 1
        elif t.text == "assert" and j <= hi and (i == lo or toks[i - 1].text != "."):
            k = j
            while k <= hi and toks[k].text not in (";",) and toks[k].line == t.line:
                k += 1
            yield i, j, k - 1


def cond_regions(toks, lo, hi, prof, lang):
    out = []
    kws = set(prof["cond_kw"])
    for i in range(lo, hi + 1):
        if toks[i].text not in kws:
            continue
        j = i + 1
        if j <= hi and toks[j].text == "let":
            j += 1
        if j <= hi and toks[j].text == "(" and lang in ("c", "cpp", "zig", "java", "csharp", "kotlin"):
            out.append((j + 1, match_close(toks, j) - 1))
            continue
        k = j
        while k <= hi and toks[k].line == toks[i].line and toks[k].text not in ("{", ":", "then", "=", "->"):
            k += 1
        out.append((j, k - 1))
    return out


def inside(regions, idx):
    return any(a <= idx <= b for a, b in regions)


# ----------------------------------------------------------------------------
# Call graphs.
# ----------------------------------------------------------------------------

def lexical_callgraph(units, prof, lang):
    names = {}
    for u in units:
        for f in u.funcs:
            names.setdefault(f.name, 0)
            names[f.name] += 1
    edges = {}
    for u in units:
        for f in u.funcs:
            lo, hi = f.body
            callees = edges.setdefault(f.name, set())
            for i in range(lo, hi + 1):
                t = u.toks[i]
                if t.text not in names:
                    continue
                nxt = u.toks[i + 1].text if i + 1 < len(u.toks) else ""
                prev = u.toks[i - 1].text if i > 0 else ""
                if lang == "haskell":
                    callees.add((t.text, t.line))
                    continue
                if nxt != "(" and not (prof["assert_bang"] and nxt == "!"):
                    continue
                if prev in (".", "->", "::", "?."):
                    recv = u.toks[i - 2].text if i > 1 else ""
                    if recv not in ("this", "self", "Self") and names[t.text] > 1:
                        continue
                callees.add((t.text, t.line))
    return edges


def gcc_callgraph(root, units, lang, workdir, include_dirs, defines):
    """Compile every C/C++ unit with the mandated flags and -fcallgraph-info.

    Returns (edges, nodes_info, diagnostics, ok). Edges map caller -> set of
    (callee, line). nodes_info maps function -> dynamic stack flag.
    """
    cc = shutil.which("g++" if lang == "cpp" else "gcc")
    if cc is None:
        return None
    flags = C_WARNINGS + (CPP_ONLY_WARNINGS if lang == "cpp" else C_ONLY_WARNINGS)
    std = "-std=c++20" if lang == "cpp" else "-std=c17"
    edges, dyn, diags = {}, {}, []
    ok = True
    srcs = [u.path for u in units if not u.path.endswith((".h", ".hpp", ".hh"))]
    for idx, path in enumerate(srcs):
        obj = Path(workdir) / ("cg%d.o" % idx)
        common = ["-I" + d for d in include_dirs] + ["-D" + d for d in defines] + [str(root / path)]
        # Pass 1: the canonical strict compile; any diagnostic is an R9 finding.
        res = subprocess.run([cc, std, "-fsyntax-only"] + flags + common,
                             capture_output=True, text=True, errors="replace", cwd=root)
        if res.returncode != 0:
            ok = False
        # Pass 2: call graph and stack usage, warnings off so it always completes.
        subprocess.run([cc, std, "-O0", "-w", "-c", "-fcallgraph-info=su,da", "-o", str(obj)] + common,
                       capture_output=True, text=True, errors="replace", cwd=root)
        for ln in res.stderr.splitlines():
            m = re.match(r"^(.*?):(\d+):\d+: (warning|error): (.*)$", ln)
            if m:
                diags.append((os.path.relpath(m.group(1), root) if os.path.isabs(m.group(1))
                              else m.group(1), int(m.group(2)), m.group(4)))
        ci = obj.with_suffix(".ci")
        if not ci.exists():
            continue
        nodes = {}
        lines = ci.read_text(errors="replace").splitlines()
        for ln in lines:
            m = re.match(r'\s*node: \{ title: "([^"]+)" label: "([^"]*)"', ln)
            if not m:
                continue
            label = m.group(2).split("\\n")
            sig = label[0]
            nm = re.findall(r"([A-Za-z_~]\w*)\s*\(", sig)
            name = nm[0] if nm else sig
            loc = label[1] if len(label) > 1 else ""
            fpath = loc.rsplit(":", 2)[0] if loc.count(":") >= 2 else ""
            in_project = bool(fpath) and str((root / fpath).resolve()).startswith(str(root)) and \
                "/vendor/" not in fpath and "/dependencies/" not in fpath and \
                not fpath.startswith(("vendor/", "dependencies/"))
            nodes[m.group(1)] = (name, in_project)
            if in_project and any(re.match(r"^[1-9]\d* dynamic objects", x) for x in label) or \
                    (in_project and any("(dynamic" in x for x in label)):
                dyn[name] = True
        for ln in lines:
            m = re.match(r'\s*edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"(?: label: "([^"]*)")?', ln)
            if not m:
                continue
            src_name, src_proj = nodes.get(m.group(1), (m.group(1).split(":")[-1], False))
            if not src_proj:
                continue
            dst = "__indirect_call" if m.group(2) == "__indirect_call" else \
                nodes.get(m.group(2), (m.group(2).split(":")[-1], False))[0]
            line = int(m.group(3).rsplit(":", 2)[1]) if m.group(3) and m.group(3).count(":") >= 2 else 0
            edges.setdefault(src_name, set()).add((dst, line))
    return edges, dyn, diags, ok


def cycles(edges):
    """Return the set of functions taking part in a call cycle (Tarjan SCC)."""
    index, low, stack, on, out = {}, {}, [], set(), set()
    counter = [0]
    adj = {k: {d for d, _ in v} for k, v in edges.items()}
    nodes = list(adj)
    for start in nodes:
        if start in index:
            continue
        work = [(start, iter(sorted(adj.get(start, ()))))]
        index[start] = low[start] = counter[0]
        counter[0] += 1
        stack.append(start)
        on.add(start)
        while work:
            v, it = work[-1]
            advanced = False
            for w in it:
                if w not in adj:
                    continue
                if w not in index:
                    index[w] = low[w] = counter[0]
                    counter[0] += 1
                    stack.append(w)
                    on.add(w)
                    work.append((w, iter(sorted(adj.get(w, ())))))
                    advanced = True
                    break
                if w in on:
                    low[v] = min(low[v], index[w])
            if advanced:
                continue
            work.pop()
            if work:
                low[work[-1][0]] = min(low[work[-1][0]], low[v])
            if low[v] == index[v]:
                comp = []
                while True:
                    w = stack.pop()
                    on.discard(w)
                    comp.append(w)
                    if w == v:
                        break
                if len(comp) > 1 or v in adj.get(v, ()):
                    out.update(comp)
    return out


# ----------------------------------------------------------------------------
# Rule checks.
# ----------------------------------------------------------------------------

class Checker:
    def __init__(self, root, lang, units, cobra, workdir, cfg):
        self.root = root
        self.lang = lang
        self.prof = PROFILES[lang]
        self.units = units
        self.cobra = cobra
        self.workdir = workdir
        self.cfg = cfg
        self.findings = []
        self.notes = []
        self.gc = self.prof.get("gc", False)
        self.exempt = self.prof.get("exempt", {})
        self.fn_by_name = {}
        for u in units:
            for f in u.funcs:
                self.fn_by_name.setdefault(f.name, []).append(f)
        self.cg = None

    def add(self, rule, check, file, line, msg):
        if rule in self.exempt:
            return
        self.findings.append(Finding(rule, check, file, line, msg))

    @staticmethod
    def is_init(name):
        return name == "init" or name.endswith("_init") or name.startswith("init_") or \
            name.endswith("Init") or name == "main"

    # -- R3 ------------------------------------------------------------------
    RUST_ALLOC_TYPES = {
        "Box", "Vec", "String", "Rc", "Arc", "HashMap", "BTreeMap", "HashSet",
        "BTreeSet", "VecDeque", "Cow", "PathBuf", "OsString", "Mutex", "RwLock",
        "Cell", "RefCell",
    }
    RUST_ALLOC_CTORS = {"new", "with_capacity", "from", "from_iter", "new_uninit"}

    def _alloc_token(self, u, i, alloc, akw):
        t = u.toks[i]
        nxt = u.toks[i + 1].text if i + 1 < len(u.toks) else ""
        prv = u.toks[i - 1].text if i > 0 else ""
        if t.text in akw:
            return True
        if self.lang == "rust":
            if t.text in self.RUST_ALLOC_CTORS and prv == "::" and i > 1 and \
                    u.toks[i - 2].text in self.RUST_ALLOC_TYPES and nxt == "(":
                return True
            if t.text in ("vec", "format") and nxt == "!":
                return True
            if t.text in alloc - self.RUST_ALLOC_CTORS - {"vec", "format"} \
                    and prv == "." and nxt == "(":
                return True
            return False
        return t.text in alloc and nxt == "(" and prv != "->"

    def r3(self):
        allowed = set(self.prof.get("alloc_files", []))
        alloc = set(self.prof["alloc"])
        akw = set(self.prof["alloc_kw"])
        alloc_units = [u for u in self.units if Path(u.path).name in allowed]

        if not alloc_units:
            self.add("R3", "R3.alloc_file", "(project)", 0,
                     "no allocation file; create one of: %s" % ", ".join(sorted(allowed)))
        elif not any(f.name == "alloc_init" for u in alloc_units for f in u.funcs):
            self.add("R3", "R3.alloc_init", alloc_units[0].path, 0,
                     "the allocation file must define alloc_init")

        main_funcs = [f for u in self.units for f in u.funcs if f.name.lower() == "main"]
        if not main_funcs:
            self.add("R3", "R3.main", "(project)", 0, "no main function found")
        else:
            called = False
            for u in self.units:
                for f in u.funcs:
                    if f.name.lower() != "main":
                        continue
                    lo, hi = f.body
                    if any(u.toks[i].text == "alloc_init" for i in range(lo, hi + 1)):
                        called = True
            if not called:
                self.add("R3", "R3.alloc_init_call", main_funcs[0].file,
                         main_funcs[0].line,
                         "main must call alloc_init before the server starts")

        for u in self.units:
            if Path(u.path).name in allowed:
                continue
            for i, t in enumerate(u.toks):
                if self._alloc_token(u, i, alloc, akw):
                    self.add("R3", "R3.alloc", u.path, t.line,
                             "'%s' allocates or frees memory outside the allocation file" % t.text)

    # -- R9 ------------------------------------------------------------------
    def r9(self, binary, build_log):
        self.r9_vendoring()
        self.r9_flags(build_log)
        if binary:
            self.r9_binary(binary)
        else:
            self.notes.append("R9 binary: not checked (pass --binary or set binary in hackathon.toml)")

    def r9_dockerfile(self):
        """The build contract: Dockerfile.build with digest-pinned base images."""
        p = self.root / "Dockerfile.build"
        if not p.is_file():
            self.add("R9", "R9.build_contract", "Dockerfile.build", 0,
                     "Dockerfile.build is missing; it must build the binary offline")
            return
        stages = set()
        for k, line in enumerate(p.read_text(errors="replace").splitlines()):
            m = re.match(r"^\s*FROM\s+(?:--platform=\S+\s+)?(\S+)(?:\s+AS\s+(\S+))?", line, re.I)
            if not m:
                continue
            image = m.group(1)
            if m.group(2):
                stages.add(m.group(2).lower())
            if image == "scratch" or image.lower() in stages:
                continue
            if "@sha256:" not in image:
                self.add("R9", "R9.pinned_image", "Dockerfile.build", k + 1,
                         "base image '%s' must be pinned by digest (image@sha256:...)" % image)

    def r9_dependencies(self):
        """Existing projects a team builds on live in dependencies/<name>/ as git
        submodules. Their code, including the team's own patches to it, is not
        checked against R3; this only checks that each one is a submodule."""
        root = self.root
        deps = root / "dependencies"
        if not deps.is_dir():
            return
        gm = root / ".gitmodules"
        text = gm.read_text(errors="replace") if gm.exists() else ""
        paths = set(re.findall(r"^\s*path\s*=\s*(\S+)\s*$", text, re.M))
        for d in sorted(x for x in deps.iterdir() if x.is_dir()):
            rel = "dependencies/" + d.name
            if d.name == "patches":
                continue
            if rel not in paths:
                self.add("R9", "R9.dependency_submodule", rel, 0,
                         "dependencies/%s is not a git submodule listed in .gitmodules" % d.name)

    def r9_vendoring(self):
        root = self.root
        self.r9_dockerfile()
        for rel in BUILD_FILES + [p.name for p in root.glob("*.csproj")] + \
                [str(p.relative_to(root)) for p in root.glob("scripts/*.sh")] + \
                [p.name for p in root.glob("*.cabal")]:
            p = root / rel
            if not p.is_file():
                continue
            text = p.read_text(errors="replace")
            for pat in NETWORK_FETCH:
                for m in re.finditer(pat, text):
                    line = text.count("\n", 0, m.start()) + 1
                    self.add("R9", "R9.network_fetch", rel, line,
                             "build fetches from the network ('%s'); vendor the dependency" % m.group(0))
        self.r9_dependencies()
        vend = root / "vendor"
        if vend.is_dir():
            for d in sorted(x for x in vend.iterdir() if x.is_dir()):
                if self.lang in ("rust", "go"):
                    break        # cargo vendor and go mod vendor write their own metadata.
                meta = next((d / n for n in ("VENDOR.md", "VENDOR", "UPSTREAM") if (d / n).exists()), None)
                if meta is None:
                    self.add("R9", "R9.vendor_meta", "vendor/" + d.name, 0,
                             "vendored dependency has no VENDOR.md (url, version, sha256)")
                    continue
                text = meta.read_text(errors="replace").lower()
                for key in ("url", "version", "sha256"):
                    if key not in text:
                        self.add("R9", "R9.vendor_meta", str(meta.relative_to(root)), 0,
                                 "VENDOR.md is missing '%s'" % key)
        lang = self.lang
        if lang == "rust":
            cargo = root / "Cargo.toml"
            if cargo.exists():
                text = cargo.read_text(errors="replace")
                deps = re.search(r"^\[dependencies\]\s*\n\s*[A-Za-z_]", text, re.M)
                if not (root / "Cargo.lock").exists():
                    self.add("R9", "R9.lockfile", "Cargo.toml", 0, "Cargo.lock must be committed")
                cfg = root / ".cargo" / "config.toml"
                if deps and not (cfg.exists() and "vendor" in cfg.read_text(errors="replace")):
                    self.add("R9", "R9.vendor_config", ".cargo/config.toml", 0,
                             "crates must be vendored: run cargo vendor and replace crates-io "
                             "with the vendor directory")
        if lang == "go":
            mod = root / "go.mod"
            if mod.exists() and re.search(r"^require\b", mod.read_text(errors="replace"), re.M) and \
                    not (root / "vendor" / "modules.txt").exists():
                self.add("R9", "R9.vendor_config", "go.mod", 0, "modules must be vendored (go mod vendor)")
        if lang == "zig":
            zon = root / "build.zig.zon"
            if zon.exists():
                text = zon.read_text(errors="replace")
                for m in re.finditer(r"\.url\s*=", text):
                    self.add("R9", "R9.vendor_config", "build.zig.zon", text.count("\n", 0, m.start()) + 1,
                             "dependency uses .url; vendor it and use .path")
        if lang == "haskell":
            proj = root / "cabal.project"
            if not proj.exists() or "active-repositories: :none" not in proj.read_text(errors="replace"):
                self.add("R9", "R9.vendor_config", "cabal.project", 0,
                         "cabal.project must set 'active-repositories: :none' and list vendored packages")
        if lang == "csharp":
            cfg = next((root / n for n in ("nuget.config", "NuGet.Config") if (root / n).exists()), None)
            if cfg is None or "<clear" not in cfg.read_text(errors="replace"):
                self.add("R9", "R9.vendor_config", "nuget.config", 0,
                         "nuget.config must <clear/> package sources and point at vendor/")

    def r9_flags(self, build_log):
        lang = self.lang
        if lang in ("c", "cpp"):
            if self.cg is None:
                self.add("R9", "R9.compile", "(project)", 0,
                         "could not run the canonical %s compile (compiler missing)" % lang)
                return
            for path, line, msg in self.cg[2]:
                self.add("R9", "R9.warning", path, line, msg)
            if not self.cg[3] and not self.cg[2]:
                self.add("R9", "R9.compile", "(project)", 0, "canonical compile failed")
            self.r9_build_log(build_log)
            return
        flags = self.prof.get("warn_flags") or []
        corpus = ""
        for rel in BUILD_FILES + ["src/main.rs", "src/lib.rs"]:
            p = self.root / rel
            if p.is_file():
                corpus += p.read_text(errors="replace") + "\n"
        for p in list(self.root.glob("*.csproj")) + list(self.root.glob("*.cabal")):
            corpus += p.read_text(errors="replace") + "\n"
        for flag in flags:
            forms = WARN_FLAG_FORMS.get(flag, [re.escape(flag)])
            if not any(re.search(f, corpus) for f in forms):
                self.add("R9", "R9.warn_flags", "(build)", 0,
                         "required strict warning setting '%s' not found in the build configuration" % flag)
        self.r9_build_log(build_log)

    def r9_build_log(self, build_log):
        if not build_log:
            self.notes.append("R9 build log: not scanned (pass --build-log)")
            return
        for k, line in enumerate(build_log.splitlines()):
            if re.search(self.prof["warn_re"], line):
                self.add("R9", "R9.warning", "(build log)", k + 1, line.strip()[:200])

    def r9_binary(self, path):
        p = Path(path)
        if not p.is_file():
            self.add("R9", "R9.binary", str(path), 0, "binary not found")
            return
        info = elf_info(p.read_bytes())
        if info is None:
            self.add("R9", "R9.binary", str(path), 0, "not an ELF file")
            return
        if info["class"] != 64 or info["machine"] != 62:
            self.add("R9", "R9.binary", str(path), 0, "binary is not linux/amd64 (ELF64 x86-64)")
        if info["interp"]:
            self.add("R9", "R9.static", str(path), 0, "binary is dynamically linked (has PT_INTERP)")
        if info["needed"]:
            self.add("R9", "R9.static", str(path), 0,
                     "binary depends on shared libraries (%d DT_NEEDED entries)" % info["needed"])


def match_back(toks, i):
    depth = 0
    for j in range(i, -1, -1):
        if toks[j].text == ")":
            depth += 1
        elif toks[j].text == "(":
            depth -= 1
            if depth == 0:
                return j
    return 0


def elf_info(data):
    """Minimal ELF64 reader: class, machine, PT_INTERP, DT_NEEDED count, sections."""
    import struct
    if data[:4] != b"\x7fELF":
        return None
    cls = 64 if data[4] == 2 else 32
    if cls != 64:
        return {"class": 32, "machine": 0, "interp": False, "needed": 0, "sections": {}}
    machine = struct.unpack_from("<H", data, 18)[0]
    phoff, shoff = struct.unpack_from("<QQ", data, 32)
    phentsize, phnum, shentsize, shnum, shstrndx = struct.unpack_from("<HHHHH", data, 54)
    interp = False
    dyn_off = dyn_size = 0
    for k in range(phnum):
        p_type, _, p_offset, _, _, p_filesz = struct.unpack_from("<IIQQQQ", data, phoff + k * phentsize)
        if p_type == 3:
            interp = True
        elif p_type == 2:
            dyn_off, dyn_size = p_offset, p_filesz
    needed = 0
    for k in range(0, dyn_size, 16):
        tag, _ = struct.unpack_from("<qQ", data, dyn_off + k)
        if tag == 0:
            break
        if tag == 1:
            needed += 1
    sections = {}
    if shoff and shnum and shstrndx < shnum:
        base = shoff + shstrndx * shentsize
        str_off = struct.unpack_from("<Q", data, base + 24)[0]
        for k in range(shnum):
            off = shoff + k * shentsize
            name_off = struct.unpack_from("<I", data, off)[0]
            s_offset, s_size = struct.unpack_from("<QQ", data, off + 24)
            end = data.find(b"\0", str_off + name_off)
            name = data[str_off + name_off:end].decode(errors="replace")
            if name == ".GCC.command.line":
                sections[name] = data[s_offset:s_offset + s_size].replace(b"\0", b" ").decode(errors="replace")
    return {"class": cls, "machine": machine, "interp": interp, "needed": needed, "sections": sections}


# ----------------------------------------------------------------------------
# Driver.
# ----------------------------------------------------------------------------

def load_config(root):
    p = root / "hackathon.toml"
    if not p.exists():
        return {}
    with open(p, "rb") as fh:
        return tomllib.load(fh)


def collect_sources(root, prof, src_dirs):
    out = []
    for d in src_dirs:
        base = root / d
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*")):
            rel = p.relative_to(root)
            if any(part in EXCLUDED_DIRS for part in rel.parts[:-1]) or not p.is_file():
                continue
            if p.suffix in prof["exts"]:
                out.append(str(rel))
    return out


def foreign_sources(root, lang, src_dirs):
    allowed = set(PROFILES[lang]["exts"])
    if lang == "cython":
        allowed |= {".py", ".pxi"}
    code_exts = set()
    for prof in PROFILES.values():
        code_exts.update(prof["exts"])
    code_exts |= {".py", ".js", ".ts", ".rb", ".php", ".lua", ".pl", ".java", ".scala", ".swift",
                  ".m", ".mm", ".nim", ".ml", ".d", ".jl", ".ex", ".exs", ".clj", ".dart"}
    bad = []
    for d in src_dirs:
        base = root / d
        if not base.is_dir():
            continue
        for p in base.rglob("*"):
            rel = p.relative_to(root)
            if any(part in EXCLUDED_DIRS for part in rel.parts[:-1]) or not p.is_file():
                continue
            if p.suffix in code_exts and p.suffix not in allowed:
                bad.append(str(rel))
    return bad


def tokenise_units(cobra, root, files, prof, lang, workdir, formatter_cfg=None):
    """Sanitise (and optionally reformat) files into workdir and tokenise them."""
    work = Path(workdir)
    for rel in files:
        dst = work / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        text = (root / rel).read_text(errors="replace")
        dst.write_text(text)
    if formatter_cfg is not None:
        cmd = [c.replace("{cfg}", str(HERE / "rules")) for c in formatter_cfg]
        if shutil.which(cmd[0]):
            res = subprocess.run(cmd + files, cwd=work, capture_output=True, text=True)
            if res.returncode != 0 and lang != "rust":
                return None
        else:
            return None
    for rel in files:
        dst = work / rel
        dst.write_text(sanitise(dst.read_text(errors="replace"), prof))
    toks = cobra.tokens(files, prof["cobra_flags"], str(work))
    units = []
    for rel in files:
        code, macros = strip_directives(toks.get(rel, []), lang)
        u = Unit(rel, code, (work / rel).read_text(errors="replace").split("\n"))
        u.macros = macros
        units.append(u)
    return units


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("root", nargs="?", default=".", help="project root (default: .)")
    ap.add_argument("--lang", choices=sorted(PROFILES), help="override hackathon.toml language")
    ap.add_argument("--binary", help="path to the built server binary (R9 checks)")
    ap.add_argument("--build-log", help="file with the full build output (R9 warning scan)")
    ap.add_argument("--json", help="write findings as JSON to this file")
    ap.add_argument("--cobra", default=os.environ.get("COBRA_BIN", shutil.which("cobra") or "cobra"))
    ap.add_argument("--cobra-rules", default=os.environ.get("C_BASE"))
    args = ap.parse_args(argv)

    root = Path(args.root).resolve()
    cfg = load_config(root)
    lang = args.lang or cfg.get("language")
    if lang not in PROFILES:
        print("rulecheck: set language in hackathon.toml to one of: %s" % ", ".join(sorted(PROFILES)))
        return 2
    if not shutil.which(args.cobra) and not Path(args.cobra).exists():
        print("rulecheck: cobra not found (set COBRA_BIN or put cobra on PATH)")
        return 2
    prof = PROFILES[lang]
    src_dirs = cfg.get("source_dirs", ["src", "include"] if lang in ("c", "cpp") else ["src"])
    files = collect_sources(root, prof, src_dirs)
    if not files:
        print("rulecheck: no %s sources found under %s" % (lang, ", ".join(src_dirs)))
        return 2
    cobra = Cobra(args.cobra, args.cobra_rules)

    with tempfile.TemporaryDirectory(prefix="rulecheck-") as tmp:
        work_a = Path(tmp) / "src"
        units = tokenise_units(cobra, root, files, prof, lang, work_a)
        discover(units, prof)
        checker = Checker(root, lang, units, cobra, tmp, cfg)
        checker.cobra_dir = str(work_a)
        for f in foreign_sources(root, lang, src_dirs):
            checker.add("R9", "R9.language", f, 0, "source file in a language other than '%s'" % lang)
        if lang in ("c", "cpp"):
            inc = [str(root / d) for d in ("include", "src")]
            for dep_root in ("dependencies", "vendor"):
                inc += [str(p) for p in sorted((root / dep_root).glob("*/include"))] + \
                    [str(p) for p in sorted((root / dep_root).glob("*")) if p.is_dir()]
            defines = [d for d in cfg.get("defines", []) if re.match(r"^[A-Za-z_]\w*(=\w*)?$", d)]
            checker.cg = gcc_callgraph(root, [u for u in units], lang, tmp, inc, defines)
        checker.r3()
        build_log = Path(args.build_log).read_text(errors="replace") if args.build_log else None
        binary = args.binary or cfg.get("binary")
        if binary and not Path(binary).is_absolute():
            binary = str(root / binary)
        checker.r9(binary if binary and Path(binary).exists() else (args.binary or None), build_log)

    return report(checker, lang, files, args.json)


def report(checker, lang, files, json_path):
    findings = sorted({(f.rule, f.check, f.file, f.line, f.message): f for f in checker.findings}.values(),
                      key=lambda f: (int(f.rule[1:]), f.file, f.line))
    gh = os.environ.get("GITHUB_ACTIONS") == "true"
    print("rulecheck: language=%s files=%d functions=%d" % (
        lang, len(files), sum(len(u.funcs) for u in checker.units)))
    for f in findings:
        loc = "%s:%d" % (f.file, f.line) if f.line else f.file
        print("%-4s %-22s %s  %s" % (f.rule, f.check, loc, f.message))
        if gh and f.line:
            print("::error file=%s,line=%d,title=%s::%s" % (f.file, f.line, f.check, f.message))
    print()
    status = {}
    for rid in RULES:
        if rid == "R10":
            status[rid] = "MANUAL"
        elif rid in checker.exempt:
            status[rid] = "EXEMPT"
        else:
            status[rid] = "FAIL" if any(f.rule == rid for f in findings) else "PASS"
    for rid, desc in RULES.items():
        count = sum(1 for f in findings if f.rule == rid)
        extra = " (%d)" % count if count else ""
        if status[rid] == "EXEMPT":
            extra = " (%s)" % checker.exempt[rid]
        if status[rid] == "MANUAL":
            extra = " (checked in the code walkthrough)"
        print("  %-4s %-6s %s%s" % (rid, status[rid], desc, extra))
    for n in checker.notes:
        print("  note: " + n)
    if json_path:
        Path(json_path).write_text(json.dumps({
            "language": lang, "status": status,
            "findings": [f.__dict__ for f in findings], "notes": checker.notes}, indent=2))
    failed = any(v == "FAIL" for v in status.values())
    print("\nrulecheck: %s" % ("FAILED" if failed else "PASSED"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
