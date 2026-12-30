# Performance

## Two engines, one token stream

Every rule is a `real::regex`. The **per-rule path** tries, at each position, the rules whose pattern
can begin with the byte there (an exact first-byte index), and keeps the longest match — the lowest
index on a tie. The **DFA path** runs one `real::dfa` over a mode's rules at once: one table step per
byte, whatever the rule count.

A lexer tries the DFA in every mode by default (`dfa="auto"`, C++ `dfa_policy::automatic`). A rule joins
its mode's DFA when the lexer proves that the DFA reproduces it: its `match()` must be its longest match,
and it must need no assertion a DFA cannot represent. The other rules — a `\b`, a `$`, a lookaround, a
Unicode `\w`, a lazy delimiter — stay on the per-rule path beside the DFA, and the munch merges the two
by the same rule. The tokens are identical either way.

```pycon
>>> import scilex
>>> lx = scilex.Lexer([(0, r"\s+", True), (1, r"[a-z]+"), (2, r"\b[0-9]+\b")])
>>> lx.dfa_modes_active
['default']
>>> lx.pike_rules()     # the rule with \b stays on the per-rule path
[2]
```

A DFA takes each rule's *longest* match, while the per-rule path takes the match the rule's own priority
order prefers, and which rules keep the two equal is not visible in the syntax: `as|assert` stops at `as` on
"assert" and so stays on the per-rule path, while the lazy `x*?y` agrees on every input and joins the DFA.
The constructor decides this for every rule with `real::dfa_faithful`, exactly and not by sampling, so the
token stream is byte for byte the same either way, and so is `layout`.

`dfa="requested"` (C++ `dfa_policy::requested`) limits the DFA to the modes named in `dfa_modes`; an
empty list keeps everything on the per-rule path:

```cpp
scilex::lexer lexer(std::move(rules));   // dfa_policy::automatic: every mode is tried
lexer.dfa_modes_active();                // the modes actually accelerated
scilex::lexer pike(std::move(other_rules), {}, {}, scilex::error_policy::raise,
                   scilex::column_unit::bytes, scilex::dfa_policy::requested);  // no mode named: no DFA
```

The DFAs are built once, in the constructor, and that is their cost: under BENCHMARKS.md's stamp
(2026-10-25, arm64, `-O2`), 0.06–9.1 ms for an example grammar of one mode and about 21 ms for the Python
grammar's thirteen modes — a vigilance point only on very short inputs. A caller that builds many
short-lived lexers can pass `dfa="requested"`.

## Complexity

- The rules on a DFA cost **O(n·Q)** together on every input, `Q` the DFA's states: each walk is
  memoized over the source, so a state a walk proved leads to no accept stops every later walk that
  reaches it.
- The rules on the per-rule path cost **O(n·S·m)**, `S` the longest scan a rule makes before its
  threads die and `m` its program size. Grammars whose rules stop scanning near their tokens are linear;
  a rule that scans far and loses at every position is quadratic.
- No input is exponential: REAL never backtracks.

The memo costs nothing until a walk runs more than 32 bytes past its last accept; from then on it holds
up to one bit per source byte for each DFA state such a stretch passed, at most Q·n bits per mode. A
`scan()` over an input that never arms it holds only the source and the mode stack.

## Measured

The nine example grammars that run wholly on their DFAs lex at 80–150 MB/s, against 3.6–43 MB/s on the
per-rule path alone: 3.2× to 37.4× on arm64, and 4.5× to 25× on x86-64, where the per-rule path reads lower.
The four that keep a rule on the per-rule path gain 1.4× to 4.1×. Through the Python binding SciLex is 2.1×
faster than a `re`-based tokenizer on the benign case measured, and ahead of Pygments and tree-sitter on the
cross-tool corpora; flex, a code generator, remains about 6× faster than the binding. The tables, their stamps and their
method are in
[BENCHMARKS.md](https://github.com/RECHE23/scilex/blob/main/BENCHMARKS.md).

## Choosing patterns

- Pin `(?a)` (or `real::flags::ascii`) where identifiers are ASCII by specification: an ASCII `\w` stays
  on the DFA, a Unicode `\w` does not.

  This is the grammar author's choice. Written `\w+` (or `[^\W\d]\w*`) with the default flags, an identifier
  rule reads Unicode identifiers — `café`, `変数` — as Python 3 does; but a Unicode `\w` expands into more
  UTF-8 byte transitions than a DFA is built from, and `\b` is an assertion no DFA represents, so such a rule
  stays on the per-rule path beside its mode's DFA (`pike_rules(mode)` names it). The narrower Unicode `\d`
  and `\s` stay on the DFA. The `python-unicode` example (`scilex --example python-unicode`), identical to
  `python` but for that one rule, runs at 71.4 MB/s against 18.4 MB/s on the per-rule path alone (3.9×; the
  same stamp, 256 KiB); Julia's Unicode identifiers cost its DFA more (1.4×). With `(?a)` the two tokenize
  ASCII input identically: they differ only on non-ASCII input, and on whether the mode can be a DFA.
- Prefer a greedy delimiter written so that its `match()` is its longest match — `"(?:[^"\\]|\\.)*"`
  rather than `".*?"` — which keeps the rule on the DFA.
- Give recovery-heavy rules a definite leading byte, so error runs are skipped a byte test at a time.
