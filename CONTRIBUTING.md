# Contributing to SciLex

SciLex is a header-only C++20 contextual lexer on [REAL](https://github.com/RECHE23/real-regex), with an abi3 Python
binding (`scilex`) and a command-line lexer (`scilex`). [docs/design.dox](docs/design.dox) is its tour and
[docs/spec.dox](docs/spec.dox) its contract: what a token is, which rule wins, what an error carries, what a scan
costs. A few practices keep its tokens right and its gates honest.

## Building and testing

The library needs only a C++20 compiler and REAL's headers. The test suite, the binding and the lint tooling also need
[SciForge](https://github.com/RECHE23/sciforge) (the test harness, the binding substrate, the lint configuration and
the release steps). Both are checked out **as siblings**, at the tags CI pins (`SCILEX_REAL_TAG` and `SCIFORGE_TAG` in
`CMakeLists.txt`):

```
Projects/
  scilex/          <- here
  real-regex/      <- git clone https://github.com/RECHE23/real-regex
  sciforge/        <- git clone https://github.com/RECHE23/sciforge
```

The example grammars are held to the lexers of their languages (`tests/oracle/`: CPython's `tokenize`, Clang, Expat,
PyYAML, tinycss2, JuliaSyntax); `make oracle-venv` installs the Python ones, at the pins of
`tests/oracle/requirements.txt`, into `build/.venv-oracle`. Julia's check is skipped with a warning where no `julia`
is installed; CI runs it.

Then, from `scilex/`:

```sh
make check-commit   # before each commit: format, versions, pins, symbol hygiene, the suite under coverage at 100 %
make check-push     # before each push: the above, Doxygen and the site, MISRA, the examples and every oracle, the
                    # fuzz oracles, the Python suite and its stubs, lint, GCC, ASan + UBSan, TSan
make check-release  # before a release: the push tier
```

`make help` lists the single steps. A heavy build takes `JOBS=` (`make test JOBS=3`) where memory is short.

## Changing the lexer

- **Tests** in `tests/test_<topic>.cpp` (picked up by the build's glob): every line, function, region and branch of
  the headers, the errors included (`make coverage-gate`). A behaviour `docs/spec.dox` states has its example pinned
  in `tests/test_spec.cpp` against the independent oracle `fuzz/reference.hpp`.
- **The oracles agree**: `make fuzz-check` and `make exhaustive-lex` compare the lexer with `fuzz/reference.hpp` on
  drawn and on every small rule set and input; a new rule option or mode feature is added to the reference first.
- **The binding follows**: a function or property added to `python/src/_scilex.cpp` or `python/scilex/__init__.py`
  is added to `python/scilex/__init__.pyi` too (`make python-stubtest`), with a test in `python/tests/`. What the
  binding raises is a `scilex.error` and the built-in type of its kind (`scilex._errors`).
- **An example grammar** (`examples/<language>.hpp`) has a `self_check()` that `make example` runs, documents its
  honest scope at its top, and, where its language has a reference lexer, an oracle in `tests/oracle/` that compares
  the token streams on a real corpus.
- **Benchmarks** (`make bench-lex`, `make bench`) inform; they never gate. A figure quoted in the README or the
  design tour comes from `BENCHMARKS.md` and carries its stamp.

## Conventions the gates and the tests hold

- **A gate's green means the gate ran.** A new check is shown to fail once, with its subject broken on purpose
  (`make check-sabotage` does it for the oracles), before it is trusted. A gate whose tool is missing says so and fails,
  or skips with a warning where CI is the backstop; it never passes silently.
- **A token stream is checked, not only compared.** Where a grammar has a reference lexer, the stream is held to it
  token for token; where it has none, its self-check states the tokens.
- **Comments state constraints, not history.** Say why the code must be as it is (a bound, a compiler's behaviour, a
  measured cost); the history belongs in the commit message.
- **Commits** follow the conventional form (`fix(lexer): …`, `feat(python): …`), one subject each, and are the
  maintainer's alone (`tools/check_commits.sh`, CI's `commits` job).
- **A change that can break code or the tokens it depends on** is listed under **Breaking** in `CHANGELOG.md` and held
  for a month's first release ([RELEASING.md](RELEASING.md)).

## Reporting

Bugs and wrong tokens: an issue with the grammar, the input and the expected tokens (or the seed and case a fuzz
oracle printed). Security issues: see [SECURITY.md](SECURITY.md).
