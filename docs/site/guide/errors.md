# Errors and recovery

## What stops a scan

| cause | message begins | under `errors="token"` |
| --- | --- | --- |
| a byte no rule of the active mode can begin | `no rule matches in mode '…'` | an ERROR token |
| a winning match of length zero | `zero-length match in mode '…'` | still fatal |
| a pop at the root mode | `cannot pop the mode stack` | an ERROR token of the popping token's bytes |
| a push past `max_mode_depth` | `cannot push another mode` | still fatal |
| input ending inside a pushed mode | `unterminated mode '…'` | a zero-width ERROR token at the end |

In C++ each is a `scilex::lex_error` whose `where()` is the position; in Python a `scilex.LexError`
(a subclass of `scilex.error`) with `.position` and, where the source is known, `.context` — a few
bytes either side of the offending one, fenced in `‹ ›`:

```pycon
>>> import scilex
>>> lx = scilex.Lexer([(0, r"\s+", True), (1, r"[a-z]+")])
>>> try:
...     lx.tokenize("abc @ def")
... except scilex.LexError as error:
...     print(error)
...     print(error.position.line, error.position.column, repr(error.context))
no rule matches in mode 'default' (entered at 1:1); at line 1, column 5: abc ‹@› def
1 5 'abc ‹@› def'
```

`scilex.LayoutError` and `scilex.GrammarError` are the other two subclasses: indentation that cannot be
laid out, and a malformed `.lex` grammar.

Whatever SciLex raises is a `scilex.error` and also the built-in type of its kind: `except scilex.error`
takes it all, and `except ValueError` still takes a refused argument and the three errors above; a
wrong-typed argument is a `TypeError` too. Only `MemoryError`, and `OSError` from reading a grammar file,
pass as they are. In C++, every exception is a `scilex::error` and the standard exception of its kind:
`catch (const scilex::error&)` takes them all, `catch (const std::invalid_argument&)` still takes a refused
argument, and `lex_error`, `layout_error` and `grammar_error` are `std::runtime_error`s.

## Recovery

`errors="token"` (C++: `scilex::error_policy::token`) turns each maximal run of bytes no rule can begin
into one token of the reserved kind `ERROR`, holding exactly those bytes, and resumes where a rule
matches again:

```pycon
>>> lx = scilex.Lexer([(0, r"\s+", True), (1, r"[a-z]+")], errors="token")
>>> [(t.kind == scilex.ERROR, t.lexeme) for t in lx.tokenize("abc @#! def")]
[(False, 'abc'), (True, '@#!'), (False, 'def')]
```

The run stays in its mode and fires no transition. Finding where it ends costs a first-byte test per
position, so a noisy input stays cheap; a rule that scans far before failing is what makes recovery
expensive on a long run, which a definite leading byte avoids.

A token whose rule pops the root mode — a closing bracket with no opening one — has nothing to return to.
Under recovery its bytes become one ERROR token, even when its rule skips, and lexing goes on at the root:

```pycon
>>> brackets = scilex.Lexer([
...     (1, r"[a-z]+", False, ["default", "paren"]),
...     (2, r"\(", False, ["default", "paren"], ("push", "paren")),
...     (3, r"\)", False, ["paren"], ("pop",)),
...     (4, r"\)", False, ["default"], ("pop",)),
... ], errors="token")
>>> [(t.kind == scilex.ERROR, t.lexeme) for t in brackets.tokenize("(a)b)c")]
[(False, '('), (False, 'a'), (False, ')'), (False, 'b'), (True, ')'), (False, 'c')]
```

A zero-length winning match and a push past `max_mode_depth` stay fatal under either policy.
