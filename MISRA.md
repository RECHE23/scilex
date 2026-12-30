# MISRA C++:2023 deviations

`make misra` runs clang-tidy with the **shared SciForge profile** (`lint/clang-tidy-misra` in
SciForge), which covers a material subset of MISRA C++:2023 through the cppcoreguidelines, cert,
bugprone, hicpp and misc modules. The scope is SciLex's own headers (`--header-filter='include/scilex/.*'`;
a synthetic translation unit instantiates the lexer so the code is checked). The profile's deviations —
the checks left disabled there because they conflict with idiomatic header-library choices — apply to
SciLex as they do to the rest of the ecosystem and are documented in SciForge's own MISRA notes.

SciLex adds no repo-specific disabled checks. It carries exactly **two** in-source suppressions, each with a
structural reason to suppress rather than rewrite:

## Suppressions

### `clang-analyzer-core.NonNullParamChecker` (lexer.hpp)

In the shared per-rule munch, the analyzer cannot see that the pattern pointer is non-null on the path
that reaches `rules_[idx].pattern.match(rest)`, and flags a possible null dereference. It is a proven
false positive: the index comes from the dispatch tables, which only ever hold valid rule indices. A
defensive bounds/null guard here would be an **unreachable branch**, which the 100%-4D coverage gate
rejects — so the false positive is suppressed at the site rather than papered over with dead code.

### `cppcoreguidelines-macro-usage` / `cppcoreguidelines-macro-to-enum` / `modernize-macro-to-enum` (version.hpp)

`SCILEX_VERSION_MAJOR`, `_MINOR` and `_PATCH` are macros on purpose: a consumer reads them in `#if`, where no
`constexpr` constant or enumerator is visible, `SCILEX_VERSION_STRING` is built from them by stringization, which only
the preprocessor does, and `make release-bump` and `make version-check` rewrite and read them by their `#define`
lines. The block that defines them is suppressed for these three checks alone.

Every other MISRA-relevant concern is handled by keeping the check enabled and satisfying it, not by
deviating.
