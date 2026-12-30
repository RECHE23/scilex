# Modes

A flat rule list cannot separate contexts where the same byte means different things: `{` opens an
f-string interpolation but a dict elsewhere, `<` opens a tag in XML content but is a character inside
CDATA. A **mode** is a set of rules active together. A rule names the modes it is active in and may
change the mode when it wins:

- **push** enters a mode, remembering the current one — a nested context;
- **pop** returns to the mode below;
- **set** replaces the current mode, the depth unchanged.

Maximal munch, the tie-break by rule order and the first-byte dispatch run per mode; a rule list
without modes is one mode, `default`.

```pycon
>>> import scilex
>>> NAME, OPEN, TEXT, LB, RB, CLOSE = range(6)
>>> fstr = scilex.Lexer([
...     (NAME, r"[a-z]+", False, ["default", "interp"]),                  # code, in both places
...     (OPEN, r'f"', False, ["default", "interp"], ("push", "fstr")),
...     (TEXT, r'[^{}"]+', False, ["fstr"]),
...     (LB, r"\{", False, ["fstr"], ("push", "interp")),
...     (CLOSE, r'"', False, ["fstr"], ("pop",)),
...     (RB, r"\}", False, ["interp"], ("pop",)),
... ])
>>> [t.kind for t in fstr.tokenize('f"hi {name}"')]
[1, 2, 3, 0, 4, 5]
>>> [t.mode for t in fstr.tokenize('f"hi {name}"')]
['default', 'fstr', 'fstr', 'interp', 'interp', 'fstr']
```

Each token records the mode it was lexed in — the mode *before* its rule's transition — which is
what {doc}`layout` reads to tell structural lines from continuations.

In C++ the same rules set `in_mode` and `action`:

```cpp
using op = scilex::mode_action::op;
scilex::rule open {.kind = OPEN, .pattern = real::regex("f\"")};
open.in_mode = {"default", "interp"};
open.action  = scilex::mode_action {.operation = op::push, .target = "fstr"};
```

In Python a rule's action is `None`, `("push", mode)`, `("set", mode)` or `("pop",)`. A plain
`(kind, pattern, skip)` rule needs neither the modes nor the action, so a grammar without modes is unaffected.

## The token before

Some decisions depend only on the token before, not on a region of text: in JavaScript a `/` after an
operand divides, and anywhere else opens a regular expression literal. A mode per context would have to
be entered and left around every operand. Instead a rule can name the kinds of the previous token:
`after` makes it active only right after a token of one of those kinds, `not_after` everywhere else.

```pycon
>>> WS, NAME, NUMBER, CLOSE, DIVIDE, REGEX = range(6)
>>> operands = [NAME, NUMBER, CLOSE]
>>> js = scilex.Lexer([
...     (WS, r"\s+", True),
...     (NAME, r"(?a)[A-Za-z_]\w*"),
...     (NUMBER, r"[0-9]+"),
...     (CLOSE, r"\)"),
...     (DIVIDE, "/", False, [], None, operands),                      # after
...     (REGEX, r"/[^/\n]+/[a-z]*", False, [], None, None, operands),  # not_after
... ])
>>> [(t.kind, t.lexeme) for t in js.tokenize("a / b")]
[(1, 'a'), (4, '/'), (1, 'b')]
>>> [(t.kind, t.lexeme) for t in js.tokenize("/ab+/g")]
[(5, '/ab+/g')]
```

The previous token is the last one emitted, in whatever mode: a skipped match (whitespace, a comment) is
not one, an error run under {doc}`error recovery <errors>` is (`scilex.ERROR`), and before the first token
it is `scilex.END_OF_INPUT`, so `after=[scilex.END_OF_INPUT]` keeps a rule to the start of the input. A rule
has at most one of the two. The lexer gives a mode one DFA for each distinct set of rules the previous
token leaves active, so the choice costs nothing per token. In C++ the fields are `rule::after` and
`rule::not_after`; in a `.lex` grammar the options `after=` and `not_after=` name rules
({doc}`grammar-format`).

## The start of a line

Some tokens mean something else at the start of a line: a Markdown `#` opens a heading there and is text
anywhere else, and YAML's `---` marks a document there and begins a scalar past it. The eleventh field of a
rule, `line_start`, keeps it to the start of a line (`True`) or to past it (`False`). A token begins a line
at the start of the text or right after a `\n`; past indentation it no longer does.

```pycon
>>> WS, HEADING, WORD = range(3)
>>> md = scilex.Lexer([
...     (WS, r"\s+", True),
...     (HEADING, r"#[^\n]*", False, [], None, None, None, None, None, None, True),
...     (WORD, r"\S+"),
... ])
>>> [(t.kind, t.lexeme) for t in md.tokenize("# Title\nsee #3\n")]
[(1, '# Title'), (2, 'see'), (2, '#3')]
```

A `(?<![^\n])` in front of the pattern would say the same, but a rule that reads the text before its token
stays off the DFA, and every token of its mode then pays for the general engine. The lexer gives a mode one
DFA for the start of a line and one for past it instead, as for the token before. In C++ the field is
`rule::at_line_start`; in a `.lex` grammar the options are `line_start` and `not_line_start`.

## What can go wrong

- **Input ending inside a pushed mode** is an error, `unterminated mode 'fstr' (entered at …)`, which
  names where the mode was entered.
- **A pop at the root** is an error: there is nothing to return to.
- **The stack is bounded** by `scilex::max_mode_depth` (65 536 frames, about 2 MiB): a push past it is
  an error, so an input made only of openers cannot grow the stack without end.

Under {doc}`error recovery <errors>` the first becomes a zero-width error token at the end of input,
the second an error token of the popping token's bytes, lexing on at the root; the third stays fatal. The examples `examples/python.hpp` (f-strings in every form with their format specs, brackets and explicit line
joining, thirteen modes), `examples/xml.hpp` (content and tag), `examples/yaml.hpp` (block and flow),
`examples/matlab.hpp` (nested block comments) and `examples/julia.hpp` (interpolation, nested comments) are
complete modal grammars.
