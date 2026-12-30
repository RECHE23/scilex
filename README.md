# SciLex

**A small, header-only C++20 contextual lexer built on [REAL](https://github.com/RECHE23/real-regex).**

Define an ordered set of token rules — each a `(kind, regex, skip)` triple — and SciLex tokenizes by **maximal
munch**: the longest anchored match wins, with rule order breaking ties. A rule can opt into **modes**, so the same
byte lexes differently by context (f-strings, XML tag and content, YAML block and flow), and an opt-in pass turns
indentation into NEWLINE / INDENT / DEDENT tokens. Because SciLex is a thin layer over REAL, every rule match is
linear in what it scans and ReDoS-safe by construction. It ships an abi3 Python binding (`scilex`, CPython 3.11+)
and a command-line lexer (`scilex`), and depends on nothing but REAL's headers. It follows REAL's design
principles: purity, simplicity and measured optimality.

**Documentation: <https://reche23.github.io/scilex/>** (guides, the Python reference and the Doxygen reference of
every header).

## Status

SciLex is in beta: its engine, thirteen example grammars, the Python binding and the CLI are written, tested at
100 % coverage on every dimension, fuzzed, and held to the reference lexers of their languages. Releases carry
calendar versions and are published to PyPI as `scilex`; a change that can break code waits for a month's first
release. [RELEASING.md](https://github.com/RECHE23/scilex/blob/main/RELEASING.md) says which part of the API is stable and which is still experimental (text
fed in pieces, the `.lex` format and the CLI's options, Layout Level B, the context predicates), and keeps the
correctness record.

## Scope and non-goals

- **In scope:** lexing — turning text into typed, positioned tokens — for languages whose tokens a regular
  expression describes, with the context a mode stack gives (nested f-strings, XML tags, YAML flow collections),
  rules that look at the token before or the start of the line, significant indentation (**Layout Awareness Level
  A**: insignificant modes for brackets and flow collections), and tokens whose end the indentation decides
  (**Level B**: YAML's block scalars `|` / `>` and continued plain scalars, from the open blocks' columns, as YAML's
  scanner keeps them).
- **Not yet:** heredocs (a body ended by a delimiter word, not by indentation), and a compile-time `static_lexer` (a
  baked DFA: the Phase-0 spike found that it wants build-time code generation, not `constexpr`).
- **Non-goals:** parsing (SciLex gives tokens; a parser is built on them), and generating code: the grammar stays
  run-time data, so flex's generated scanners stay faster on a fixed grammar.

## Install

```sh
pip install scilex        # the Python binding, wheels for CPython 3.11+ (abi3), and the headers
```

`scilex.get_include()` returns the installed headers' directory, to compile C++ against them (add
`real.get_include()` too: SciLex's headers include REAL's).

In C++, SciLex is header-only and needs only REAL's headers. `scilex::scilex` is the CMake target, through
`add_subdirectory`, `FetchContent` or an installed config package, which calls `find_dependency(real)`:

```cmake
# With REAL and SciLex installed under <prefix>:
find_package(scilex CONFIG REQUIRED)   # pulls in real:: transitively
target_link_libraries(app PRIVATE scilex::scilex)
```

By default the build looks for REAL in a sibling checkout (`../real-regex/include`); point it elsewhere with
`REAL_INCLUDE` (Makefile) or `-DSCILEX_REAL_INCLUDE=...` (CMake), or let CMake fetch it (`make build FETCH=1`, or
`-DSCILEX_FETCH_DEPS=ON`, with `-DSCILEX_REAL_REPO=https://… -DSCILEX_REAL_TAG=v2026.12.0` to choose the remote
and the tag).

## Quick start

```cpp
#include <scilex/scilex.hpp>

std::vector<scilex::rule> rules {
  {.kind = 0, .pattern = real::regex(R"(\s+)"), .skip = true}, // whitespace, skipped
  {.kind = 1, .pattern = real::regex("if")},                   // keyword: listed before the identifier
  {.kind = 2, .pattern = real::regex("[a-z_][a-z0-9_]*")},     // identifier
  {.kind = 3, .pattern = real::regex("[0-9]+")},               // number
  {.kind = 4, .pattern = real::regex(R"([-+*/=])")},           // operator
};
const scilex::lexer lexer {std::move(rules)};

// Lazy: one token per step (tokenize() returns them all at once).
for (const scilex::token& tok : lexer.scan("if x + 42")) {
  std::printf("%d %.*s\n", tok.kind, static_cast<int>(tok.lexeme.size()), tok.lexeme.data());
}
```

```python
import scilex

lx = scilex.Lexer([
    (0, r"\s+", True),                 # whitespace (skip)
    (1, r"[0-9]+", False),             # number
    (2, r"[A-Za-z_][A-Za-z0-9_]*", False),
])

tokens = lx.tokenize("foo 42", eof=True)      # eager
for tok in lx.scan("foo 42"):                 # lazy (a generator)
    print(tok.kind, tok.lexeme, tok.position)

stream = lx.stream()                          # text in pieces: tokenize's tokens, each once it is decided
for chunk in ("fo", "o 4", "2"):
    for tok in stream.feed(chunk):
        print(tok.lexeme)
tail = stream.finish()

try:                                          # errors with their position and context
    lx.tokenize("foo @")
except scilex.error as e:
    e.position
    e.context

laid = scilex.Layout().apply(lx.tokenize(src, eof=True))   # NEWLINE / INDENT / DEDENT
```

And from the shell, with a built-in grammar or a `.lex` file of your own:

```console
$ scilex --example json file.json
$ echo 'x = 41 + 1' | scilex my.lex
```

The [tutorial](https://reche23.github.io/scilex/tutorial.html) builds a lexer step by step.

## Capabilities

- Ordered token rules `(kind, real::regex, skip)`, matched by maximal munch: the longest match wins, rule order
  breaks ties.
- **Modes** — per-rule `in_mode` and a push / pop / set mode stack, bounded by `scilex::max_mode_depth`;
  [guide](https://reche23.github.io/scilex/guide/modes.html).
- **Context predicates** — a rule active only after (or except after) given kinds, or only at (or past) the start of
  a line: a `/` that divides after an operand and opens a regex elsewhere.
- **DFA fast path, automatic** — every mode whose DFA reproduces the per-rule munch is recognized by one `real::dfa`
  pass: 3.2–37.4× the per-rule path on the nine example grammars wholly on it, 1.4–4.1× on the four that keep a
  lookaround or a Unicode class on the per-rule path. The decision is exact, the token stream identical;
  `dfa_modes_active` and `pike_rules(mode)` show it, and `dfa_policy::requested` (Python `dfa="requested"`) limits
  it to named modes; [guide](https://reche23.github.io/scilex/guide/performance.html).
- **Layout Awareness** — NEWLINE / INDENT / DEDENT from each line's first column, insignificant modes for brackets
  and flow collections (Level A), indentation roles and tokens bounded by their block (Level B), and CPython's tab
  rule; [guide](https://reche23.github.io/scilex/guide/layout.html).
- **Positions** — byte offset, line, and a column counted in bytes, code points or UTF-16 units; each token carries
  its start and its mode, and `lexer::end_of(source, token)` gives where it ends.
- Eager `tokenize`, lazy `scan`, and **text in pieces** (`stream()`): exactly `tokenize`'s tokens, wherever the text
  is cut.
- An optional `END_OF_INPUT` token; **positioned errors** with a context snippet, and **error recovery**
  (`error_policy::token`, Python `errors="token"`) that emits unlexable bytes as error tokens and goes on.
- **Thirteen example grammars** over twelve languages — JSON, Python (twice: `python-unicode` reads Unicode
  identifiers), C++, SQL, CSS, Lisp, math, XML, YAML, and the scientific Fortran, Julia and MATLAB — five of them
  modal; the Python one lexes the standard library as CPython's tokenizer does. Each `examples/<lang>.hpp` documents
  its own scope.
- **The `.lex` grammar format** and its one parser (`scilex/grammar.hpp`, Python `parse_grammar` and
  `load_grammar`), specified on [its own page](https://reche23.github.io/scilex/guide/grammar-format.html).
- **The `scilex` CLI** — `make cli` builds it, `make install-cli` installs it; `--list`, `--example`, `--layout`,
  `--errors=token`, `--columns=`. Its output opens with `# columns: <unit>`, then one token per line: the kind, the
  escaped lexeme and `line:col`, tab-separated.

A modal grammar reads the same way — a string mode entered by a double quote and
left by the next one:

    WS	\s+	skip
    STRING	"	push=str
    TEXT	[^"\\]+	in=str
    ESCAPE	\\.	in=str
    END	"	in=str pop
    IDENT	[A-Za-z_]\w*

## Guarantees

- **No input is exponential.** No rule backtracks (REAL simulates its automata). Every rule on a DFA is memoized
  over the whole source (Reps, 1998), so those rules cost O(n × states) together on every input; a rule left on the
  per-rule path may scan far past the token that wins, so a grammar with such a rule is quadratic in the worst
  case: `a*b` and `a` kept on Pike quadruple per doubling of `aaa…`, while on the DFA they lex 256 KiB in 8.8 ms and
  double with the input (2026-09-24, arm64). `pike_rules(mode)` names those rules;
  [docs/spec.dox](docs/spec.dox) states the bound, and [SECURITY.md](https://github.com/RECHE23/scilex/blob/main/SECURITY.md) the threat model.
- **The DFA never changes a token.** Whether a rule joins its mode's DFA is decided exactly (`real::dfa_faithful`),
  not sampled; the token stream and the layout are byte for byte the per-rule path's.
- **The example grammars are held to their languages' own lexers**: CPython's `tokenize` over the standard library,
  Clang, Expat, PyYAML (over 1 107 files, its tokens and its block starts), tinycss2 and JuliaSyntax, on every push.
- **One `const` lexer serves any number of threads**, each lexing its own text — checked under ThreadSanitizer.
  In Python, `tokenize` and a stream's `feed` and `finish` release the GIL past 4 KiB;
  [guide](https://reche23.github.io/scilex/guide/threads.html).
- **One handler takes every error.** Every exception is a `scilex::error` and the standard exception of its kind
  (`catch (const std::invalid_argument&)` still takes a refused argument); in Python every error is a
  `scilex.error` and the built-in type of its kind (`except ValueError` still works), `MemoryError` and a grammar
  file's `OSError` aside; [guide](https://reche23.github.io/scilex/guide/errors.html).
- **100 % coverage on every dimension** — lines, functions, regions and branches of `include/` — in the commit
  tier and in CI.

## Toolchains

A C++20 compiler is required. These are the toolchains each push is built and tested with; an older one may work,
and is not tested:

| Toolchain | Where |
| --- | --- |
| GCC 14 | Linux x86-64: the test suite, under ASan and UBSan too |
| Clang 18 | Linux x86-64: the test suite, under ASan and UBSan too |
| GCC 13 (Ubuntu 24.04's) | Linux arm64: the CMake build, tests and install |
| MSVC (Visual Studio 2022) | Windows x64: the CMake build, tests and install |
| Apple Clang 16 | macOS arm64: the local gate (`make check-push`), not CI |

CMake 3.16 or newer; Python 3.11 or newer for the binding.

## Benchmarks

[BENCHMARKS.md](BENCHMARKS.md) has the tables, their stamps and their method. In C++ the nine example grammars
wholly on their DFAs lex at 80–150 MB/s (arm64, `-O2`). Through the Python binding SciLex is 2.1× faster than `re`
on the benign case measured there, and ahead of Pygments and tree-sitter on the two corpora of the cross-tool table;
on a ReDoS pattern SciLex stays linear while `re` explodes. flex, a code generator, remains about 6× faster.

## Documentation

- [The documentation site](https://reche23.github.io/scilex/): getting started, the tutorial, the guides (modes,
  layout, errors and recovery, positions, performance, threads, streaming, the `.lex` format) and the Python
  reference.
- [The API reference](https://reche23.github.io/scilex/api/) (Doxygen, with the coverage report), whose guided tour,
  [docs/design.dox](docs/design.dox), follows text from bytes to tokens, and whose specification,
  [docs/spec.dox](docs/spec.dox), says what a token is, which rule wins, what an error carries and what a scan costs.
- [BENCHMARKS.md](BENCHMARKS.md), [SECURITY.md](https://github.com/RECHE23/scilex/blob/main/SECURITY.md), [MISRA.md](https://github.com/RECHE23/scilex/blob/main/MISRA.md).

## Development

[CONTRIBUTING.md](https://github.com/RECHE23/scilex/blob/main/CONTRIBUTING.md) says how to build beside REAL and SciForge, install the oracles, and what a change
brings with it. From the repository:

```bash
make check-commit     # before each commit: format, versions, pins, each header alone, the suite at 100 % coverage
make check-push       # before each push: the above, the docs, MISRA, the examples and every oracle, fuzz, Python, sanitizers
make check-release    # before a release: the push tier and the long fuzzing
make full-local-gate  # every gate this machine owns, cheap first
make test             # build and run the test suite (make test CXX=g++-14 to change the compiler)
make coverage         # line-coverage summary + HTML report
make sanitize         # tests under AddressSanitizer + UndefinedBehaviorSanitizer
make lint             # clang-tidy
make format           # uncrustify, in place
make doc              # API reference (Doxygen) with embedded coverage
make python && make python-test
make fuzz             # libFuzzer + ASan/UBSan over the property oracle (FUZZ_TIME seconds)
make sabotage-help    # the sabotage harness: break one thing, run one check, put it back
```

## Changes

[CHANGELOG.md](https://github.com/RECHE23/scilex/blob/main/CHANGELOG.md) says what each release adds, changes and fixes, its breaking changes first.
`make release` cuts the next calendar version `YYYY.M.PATCH` (the patch resets each month; PEP 440 drops leading
zeros); the pushed tag builds the wheels, the sdist and the API-reference tarball, publishes them through Trusted
Publishing with a GitHub Release, and `docs.yml` deploys the reference to GitHub Pages.

## License

MIT — see [LICENSE](LICENSE).

## Author

René Chenard
