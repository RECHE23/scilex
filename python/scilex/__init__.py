r"""SciLex — a generic, ReDoS-safe maximal-munch lexer (a thin layer over REAL).

Define an ordered list of rules — ``(kind, pattern, skip)`` — and tokenize text:

    import scilex
    lx = scilex.Lexer([
        (0, r"\s+", True),                       # whitespace, skipped
        (1, r"[0-9]+", False),                   # number
        (2, r"[A-Za-z_][A-Za-z0-9_]*", False),   # identifier
    ])
    for tok in lx.tokenize("foo 42"):
        print(tok.kind, tok.lexeme, tok.position)

Token kinds are plain ints, so an :class:`enum.IntEnum` reads well as the kind set:

    from enum import IntEnum
    class Kind(IntEnum):
        WS = 0; NUMBER = 1; IDENT = 2
    lx = scilex.Lexer([(Kind.WS, r"\s+", True), (Kind.NUMBER, r"[0-9]+", False),
                       (Kind.IDENT, r"[A-Za-z_]\w*", False)])

Two access patterns: :meth:`Lexer.tokenize` returns the whole token list, while
:meth:`Lexer.scan` is a lazy generator yielding one :class:`Token` at a time (the
parser-friendly pattern — no list is built). Pass ``eof=True`` to either to get a
final token of kind :data:`END_OF_INPUT` at the end position.

For indentation-significant languages (Python-like), :class:`Layout` turns an
``eof=True`` token stream into a layout-aware one, inserting :data:`NEWLINE` /
:data:`INDENT` / :data:`DEDENT` tokens from each line's leading column.

Rules can opt into *modes* (contextual lexing): a rule may be limited to named
modes via ``in_mode`` and drive a per-scan mode stack via ``action`` (``("push",
mode)`` / ``("set", mode)`` / ``("pop",)``), so the same byte lexes differently by
context — Python f-strings are the canonical case::

    OPEN, TEXT, LB, NAME, RB, CLOSE = range(6)
    fstr = scilex.Lexer([
        (NAME, r"[A-Za-z_]\w*", False, ["default", "interp"]),  # code, shared
        (OPEN, r'f"', False, ["default", "interp"], ("push", "fstr")),
        (TEXT, r'[^{}"]+', False, ["fstr"]),
        (LB, r"\{", False, ["fstr"], ("push", "interp")),
        (CLOSE, r'"', False, ["fstr"], ("pop",)),
        (RB, r"\}", False, ["interp"], ("pop",)),
    ])
    fstr.tokenize(r'f"hi {name}"')   # OPEN, TEXT, LB, NAME, RB, CLOSE

A plain ``(kind, pattern, skip)`` rule uses neither field. Earlier rules win ties;
the longest match wins overall (maximal munch). Positions
are byte-based (SciLex's UTF-8 model): ``offset`` is a 0-based byte index,
``line``/``column`` are 1-based, a column counting bytes unless the lexer's
``columns`` says code points or UTF-16 units, and a line ends at ``\n`` only. A position matched by no
rule raises :class:`scilex.error` (aka :class:`LexerError`) carrying the failure
``.position``.
"""
import operator
import os

from scilex._scilex import (
    Position,
    Token,
    compile as _compile,
    dfa_modes_active as _dfa_modes_active,
    end_of as _end_of,
    parse_grammar as _parse_grammar,
    pike_rules as _pike_rules,
    column_unit as _column_unit,
    error,
    layout as _layout,
    real_version,
    scan_next as _scan_next,
    scan_start as _scan_start,
    stream_buffered as _stream_buffered,
    stream_feed as _stream_feed,
    stream_finish as _stream_finish,
    stream_start as _stream_start,
    stream_window as _stream_window,
    tokenize as _tokenize,
    version as _extension_version,
)
from scilex._errors import (  # scilex.errors and built-ins (Q6)
    OverflowError as _OverflowError,
    TypeError as _TypeError,
    ValueError as _ValueError,
)

_INT_MIN, _INT_MAX = -(2 ** 31), 2 ** 31 - 1  # a token kind is a C++ int
# real_version() returns the REAL version this compiled extension was built against
# (from real/version.hpp) -- compare it to the pinned real-regex version to detect a stale build.

__all__ = [
    "Lexer", "TokenStream", "Token", "Position", "Layout", "tokenize", "scan", "layout", "error",
    "LexerError", "LexError", "LayoutError", "GrammarError", "Grammar", "parse_grammar", "load_grammar", "END_OF_INPUT", "NEWLINE", "INDENT", "DEDENT", "ERROR", "get_include", "get_config",
    "real_version",
]

__version__ = "2026.10.12"

if _extension_version() != __version__:  # pragma: no cover - a stale in-place build
    raise ImportError(f"scilex: the extension was built as {_extension_version()}, the package is {__version__}: "
                      "rebuild it (make python)")

#: Reserved kind of SciLex's synthetic end-of-input token
#: (``std::numeric_limits<int>::min()``); user kinds must avoid it.
END_OF_INPUT = -2147483648

#: Reserved kind: end of a logical line, inserted by :class:`Layout` (INT_MIN + 1).
NEWLINE = -2147483647

#: Reserved kind: indentation increased — the start of a deeper block (INT_MIN + 2).
INDENT = -2147483646

#: Reserved kind: indentation decreased — the end of a block (INT_MIN + 3).
DEDENT = -2147483645

#: Reserved kind: a run of bytes no rule could lex, emitted by a lexer built with
#: ``errors="token"`` instead of raising (INT_MIN + 4), or a token whose rule pops the
#: root mode. Its ``lexeme`` is the exact offending bytes. Not the :class:`error` exception — that is unrelated.
ERROR = -2147483644

#: Alias of :class:`error`, the exception raised on an invalid pattern or
#: unlexable input. Lexing errors carry a :class:`Position` in ``.position``.
LexerError = error


class LexError(_ValueError):
    """Input no rule can lex: a byte no rule matches, a zero-length winning match, a pop at the root
    mode or a push past the mode stack's bound, or input ending inside a pushed mode. Carries
    ``.position`` (and ``.context`` where the source is known). Raised by a stream's ``feed`` or
    ``finish``, it also carries ``.tokens``: the tokens that call decided before the error, so the
    tokens of every call before it and these are all the tokens before the error, wherever the text
    was cut. A subclass of :class:`error` and of ``ValueError``."""


class GrammarError(_ValueError):
    """A malformed ``.lex`` grammar (:func:`parse_grammar`, :func:`load_grammar`). Carries ``.line``
    (1-based; 0 for a grammar-wide error such as no rules), ``.column`` (1-based byte column in the
    line; 0 when the cause has none) and ``.cause`` (the message without its location). A subclass of
    :class:`error` and of ``ValueError``."""


class Grammar:
    """A parsed ``.lex`` grammar: :attr:`rules` in the form :class:`Lexer` takes, and :attr:`names`,
    the name of each rule, indexed by its kind (a rule's kind is its position in the file).

    Build one with :func:`parse_grammar` or :func:`load_grammar`; the format is the CLI's (one rule
    per line, ``name<TAB>pattern[<TAB>options]``, options ``skip``, ``in=m1,m2`` and one of
    ``push=m``, ``set=m``, ``pop``; a line ``%insignificant m1,m2`` names the modes whose tokens carry
    no layout structure, kept in :attr:`insignificant_modes`).
    """

    def __init__(self, rules, names, insignificant_modes=()):
        self.rules = rules
        self.names = names
        self.insignificant_modes = _mode_list(insignificant_modes, "insignificant_modes")

    def name(self, kind):
        """The name of ``kind``, or ``"?"`` for a kind no rule of this grammar has (a reserved kind)."""
        return self.names[kind] if 0 <= kind < len(self.names) else "?"

    def lexer(self, insignificant_modes=None, dfa_modes=(), errors="raise", columns="bytes", dfa="auto"):
        """A :class:`Lexer` over these rules, with :class:`Lexer`'s options; `insignificant_modes` defaults
        to the grammar's own (its ``%insignificant`` lines)."""
        if insignificant_modes is None:
            insignificant_modes = self.insignificant_modes
        return Lexer(self.rules, insignificant_modes, dfa_modes, errors, columns, dfa)

    def __repr__(self):
        return f"Grammar({len(self.rules)} rules: {', '.join(self.names)})"


def parse_grammar(text, origin="<string>"):
    """Parse a ``.lex`` grammar from ``text`` (see :class:`Grammar` for the format).

    Args:
        text (str): The grammar.
        origin (str): What errors name as its origin (a path, or a label).

    Returns:
        Grammar: The rules and their names.

    Raises:
        GrammarError: On a malformed line, an invalid pattern (at its column), or no rules.
    """
    for name, value in (("text", text), ("origin", origin)):
        if not isinstance(value, str):
            raise _TypeError(f"{name} must be str, got {type(value).__name__}")
    rules, names, insignificant_modes = _parse_grammar(text, origin)
    return Grammar(rules, names, insignificant_modes)


def load_grammar(path):
    """Read and parse the ``.lex`` grammar at ``path`` (see :func:`parse_grammar`).

    Raises:
        GrammarError: If the file is malformed; ``OSError`` if it cannot be read.
    """
    with open(path, encoding="utf-8") as handle:
        return parse_grammar(handle.read(), str(path))


class LayoutError(_ValueError):
    """Indentation :meth:`Layout.apply` cannot lay out: a dedent to no open level, or (with
    ``tabs="python"``) tabs and spaces mixed so that a level is ambiguous. Carries ``.position``.
    A subclass of :class:`error` and of ``ValueError``."""


# Token and Position are C-native heap types exported by the extension (imported above): built once,
# in C, during tokenize/scan/layout — no per-token Python object construction. Their surface is
# identical to the former pure-Python classes: Position(offset, line, column) with .offset/.line/.column;
# Token(kind, lexeme, position, mode="default") with .kind/.lexeme/.position/.mode and the
# .offset/.line/.column shortcuts; both with __eq__/__hash__/__repr__ and working manual constructors.


def _codepoint_end(data, at):
    """End of the valid UTF-8 sequence starting at ``data[at]``, or ``at + 1`` when there is none."""
    if at >= len(data):
        return at
    lead = data[at]
    width = 2 if 0xC2 <= lead < 0xE0 else 3 if 0xE0 <= lead < 0xF0 else 4 if 0xF0 <= lead < 0xF5 else 1
    if width > 1:
        try:
            data[at:at + width].decode("utf-8")
        except UnicodeDecodeError:
            return at + 1
    return at + width


def _attach_position(exc, source=None, base=0):
    """Enrich a lexing :class:`error` with a structured ``.position`` and, when the
    source is known, a ``.context`` snippet around the offending byte.

    Always sets ``.position`` (from the byte fields the C++ layer attaches). When
    ``source`` is given (the tokenize/scan paths have it), also sets ``.context`` — a
    few bytes either side of the offending byte, that byte fenced in ``‹ ›`` — and
    appends the position and that snippet to the message, which keeps its cause (no rule
    matches, a pop at the root, a zero-length match, an unterminated mode, a mode stack too
    deep). Layout errors have
    no source here, so they keep ``.position`` only. Positions are **byte** offsets
    (SciLex's UTF-8 model), so the snippet is sliced from the encoded bytes: the fence holds
    the whole codepoint that starts at the offending byte when it is valid UTF-8 (the byte
    alone otherwise), and both window edges move to codepoint boundaries, so a valid
    codepoint is never cut in two. Invalid bytes decode to ``�``; building it never raises. ``base`` is the offset of ``source``'s first byte in the text, when ``source`` is only
    the part of it a :class:`TokenStream` still holds; a position outside that part (an unterminated
    mode entered in text the stream has dropped) gets the position in the message but no snippet.
    """
    offset = getattr(exc, "offset", None)
    if offset is None:
        return
    exc.position = Position(offset, exc.line, exc.column)
    if source is None:
        return
    data = source if isinstance(source, bytes) else source.encode("utf-8")
    window = 8
    at = offset - base
    if not 0 <= at <= len(data):
        exc.args = (f"{exc}; at line {exc.line}, column {exc.column}",)
        return
    here_end = _codepoint_end(data, at)
    start = max(0, at - window)
    while start < at and 0x80 <= data[start] < 0xC0:  # a continuation byte: its lead is cut off
        start += 1
    end = min(len(data), here_end + window)
    while here_end < end < len(data) and 0x80 <= data[end] < 0xC0:  # end would cut a codepoint
        end -= 1
    before = data[start:at].decode("utf-8", "replace")
    here = data[at:here_end].decode("utf-8", "replace")
    after = data[here_end:end].decode("utf-8", "replace")
    exc.context = f"{before}‹{here}›{after}"
    exc.args = (f"{exc}; at line {exc.line}, column {exc.column}: {exc.context}",)


def _mode_list(modes, field):
    """`modes`, an iterable of mode names, as a list; a bare str is refused, which would read as its letters."""
    if isinstance(modes, str):
        raise _TypeError(f"{field} must be an iterable of mode names, not a bare str (write [{modes!r}])")
    return list(modes)


def _normalize_kinds(kinds, index, field):
    """A rule's `after` or `not_after` as a list of int kinds (None or absent: none)."""
    if kinds is None:
        return []
    try:
        return [operator.index(kind) for kind in kinds]
    except TypeError:
        raise _TypeError(f"rule {index}: {field} must be a sequence of int kinds") from None


_INDENT_ROLES = (None, "entry", "key", "value", "reset")
_EXTENSIONS = (None, "block", "lines")


def _normalize_choice(value, index, field, choices):
    """A rule's Level B `indent` or `extend` field, checked against its `choices` (None: none)."""
    if value not in choices:
        expected = ", ".join(repr(choice) for choice in choices[1:])
        raise _ValueError(f"rule {index}: {field} must be None or one of {expected}, not {value!r}")
    return value


def _normalize_action(action, index):
    """Validate a rule action into ``None`` | ``("push"|"set", mode)`` | ``("pop",)``."""
    if action is None:
        return None
    if not isinstance(action, (tuple, list)) or not action:
        raise _TypeError(
            f"rule {index}: action must be None or a tuple "
            "(\"push\", mode) / (\"set\", mode) / (\"pop\",)")
    op = action[0]
    if op in ("push", "set"):
        if len(action) != 2 or not isinstance(action[1], str):
            raise _TypeError(f"rule {index}: {op!r} action needs a target mode: ({op!r}, mode)")
        return (op, action[1])
    if op == "pop":
        return ("pop",)
    raise _ValueError(f"rule {index}: unknown action {op!r} (expected 'push', 'pop' or 'set')")


class Lexer:
    """A compiled, reusable set of token rules.

    Args:
        rules (iterable): Items ``(kind, pattern[, skip[, in_mode[, action]]])``;
            ``kind`` is an int, ``pattern`` a REAL regex string, ``skip`` a bool
            (default ``False``) — when true, matches are consumed but not emitted.
            ``in_mode`` is a sequence of mode names the rule is active in (empty, the
            default, means the default mode only); ``action`` drives the per-scan mode
            stack and is ``None`` or one of ``("push", mode)`` / ``("set", mode)`` /
            ``("pop",)``. These last two are SciLex's *modes* (contextual lexing); a
            plain ``(kind, pattern, skip)`` rule needs neither. ``after`` and ``not_after``
            (sequences of kinds, or ``None``) make the rule depend on the token before.
            Three more fields, each ``None`` by default, are Layout Awareness Level B: ``indent``,
            the rule's part in the indentation the lexer tracks (``"entry"``, ``"key"``,
            ``"value"`` or ``"reset"``: YAML's ``-``, keys, ``:`` and ``---``); ``extend``, how
            its token extends over the lines below its own (``"block"``: a body indented past
            the enclosing block, YAML's ``|``; ``"lines"``: lines indented past it, YAML's
            continued plain scalar); and ``continuation``, the pattern each continued line
            holds (default: the rule's own). A mode in ``insignificant_modes`` takes no part.
            An eleventh field, ``line_start`` (``None``, ``True`` or ``False``), keeps the rule to the
            start of a line (the start of the text, or right after a ``\\n``) or to past it.
        insignificant_modes (iterable): Mode names whose tokens carry no layout
            structure (Layout Awareness Level A — see :meth:`layout`): code spanning
            lines in such a mode is treated as continuation, and it takes no part in
            Level B's indentation. Each must be a mode the rules use.
        dfa_modes (iterable): Mode names to accelerate with a DFA fast path (one DFA
            pass replaces the per-rule dispatch) when ``dfa="requested"``; under the
            default ``dfa="auto"`` every mode is tried and this adds nothing. Best-effort and invisible: a mode
            whose rules need an assertion no DFA can represent, or whose DFA would change
            an answer (a rule whose match is not its longest match, such as
            ``as|assert``), silently stays on the regular engine — see
            :attr:`dfa_modes_active`. The decision is exact, so the token stream is
            identical either way.
        errors (str): What to do at a byte no rule can lex. The default ``"raise"`` is
            unchanged — it raises :class:`error` at the first unlexable byte, exactly as
            before. ``"token"`` opts into recovery: a maximal run of unlexable bytes is
            emitted as one token of reserved kind :data:`ERROR` (its ``lexeme`` the exact
            bytes) and lexing resumes, so a whole document is tokenized in one pass. A token
            whose rule pops the root mode is emitted as one :data:`ERROR` token too, and
            lexing goes on at the root; a zero-length match and a push past the mode stack's
            bound still raise.

            Recovery cost is the cost of a *no-match* in your grammar: at each byte of an
            error run a first-byte pre-filter skips positions no rule can begin (usually
            O(1) per byte), attempting a match only where a rule might start. A rule that
            scans far before failing — an unanchored, greedy pattern with no distinguishing
            leading byte — pays that scan at every position of a long error run (on the order
            of 200 µs per position over an 8 KB run in the worst case). Prefer rules with a
            definite leading byte if recovery speed on hostile input matters.
        columns (str): The unit each token's column is counted in. The default ``"bytes"``
            is unchanged (column == byte offset within the line + 1). ``"codepoints"``
            counts Unicode scalar values; ``"utf16"`` counts UTF-16 code units (an astral
            codepoint is 2 — the unit an LSP client expects). A malformed byte counts as one
            unit in every mode. The unit is not stored on a :class:`Position` — read it back
            from :attr:`column_unit`.
        dfa (str): Which modes are tried for DFA acceleration. ``"auto"`` (the default):
            every mode, each keeping its DFA only where it reproduces the per-rule munch
            exactly. ``"requested"``: only the modes in ``dfa_modes`` (none, if empty).

    Raises:
        error: If a pattern is an invalid regex, a transition targets an empty mode, or
            ``dfa_modes`` names an unknown mode.
        ValueError: If ``insignificant_modes`` names a mode the rules do not use.
    """

    def __init__(self, rules, insignificant_modes=(), dfa_modes=(), errors="raise", columns="bytes",
                 dfa="auto"):
        if dfa not in ("auto", "requested"):
            raise _ValueError(f"dfa must be 'auto' or 'requested', not {dfa!r}")
        if errors not in ("raise", "token"):
            raise _ValueError(f"errors must be 'raise' or 'token', not {errors!r}")
        if columns not in ("bytes", "codepoints", "utf16"):
            raise _ValueError(f"columns must be 'bytes', 'codepoints', or 'utf16', not {columns!r}")
        normalized = []
        try:
            entries = list(rules)
        except TypeError:
            raise _TypeError(f"rules must be an iterable of rule tuples, got {type(rules).__name__}") from None
        for entry in entries:
            if isinstance(entry, (str, bytes)) or not hasattr(entry, "__getitem__") or len(entry) < 2:
                raise _TypeError(f"rule {len(normalized)}: expected a tuple (kind, pattern[, skip, ...]), "
                                 f"got {entry!r:.60}")
            kind, pattern = entry[0], entry[1]
            try:
                kind = operator.index(kind)
            except TypeError:
                raise _TypeError(
                    f"rule {len(normalized)}: kind must be an int, got {type(kind).__name__}") from None
            if not _INT_MIN <= kind <= _INT_MAX:
                raise _OverflowError(f"rule {len(normalized)}: kind {kind} does not fit an int")
            skip = bool(entry[2]) if len(entry) > 2 else False
            if not isinstance(pattern, str):
                raise _TypeError(
                    f"rule {len(normalized)}: pattern must be str, got {type(pattern).__name__}")
            in_mode = entry[3] if len(entry) > 3 and entry[3] is not None else ()
            if isinstance(in_mode, str):
                raise _TypeError(
                    f"rule {len(normalized)}: in_mode must be a list of mode names, not a bare str")
            try:
                in_mode = list(in_mode)
            except TypeError:
                raise _TypeError(f"rule {len(normalized)}: in_mode must be a list of mode names, "
                                 f"got {type(in_mode).__name__}") from None
            modes = []
            for mode in in_mode:
                if not isinstance(mode, str):
                    raise _TypeError(
                        f"rule {len(normalized)}: in_mode entries must be str, "
                        f"got {type(mode).__name__}")
                modes.append(mode)
            action = _normalize_action(entry[4] if len(entry) > 4 else None, len(normalized))
            after = _normalize_kinds(entry[5] if len(entry) > 5 else None, len(normalized), "after")
            not_after = _normalize_kinds(entry[6] if len(entry) > 6 else None, len(normalized), "not_after")
            if after and not_after:
                raise _ValueError(f"rule {len(normalized)}: a rule has after or not_after, not both")
            indent = _normalize_choice(entry[7] if len(entry) > 7 else None, len(normalized), "indent",
                                       _INDENT_ROLES)
            extend = _normalize_choice(entry[8] if len(entry) > 8 else None, len(normalized), "extend",
                                       _EXTENSIONS)
            continuation = entry[9] if len(entry) > 9 else None
            if continuation is not None and not isinstance(continuation, str):
                raise _TypeError(f"rule {len(normalized)}: continuation must be None or a pattern str, "
                                f"got {type(continuation).__name__}")
            line_start = entry[10] if len(entry) > 10 else None
            if line_start is not None and not isinstance(line_start, bool):
                raise _TypeError(f"rule {len(normalized)}: line_start must be None, True or False, "
                                f"got {type(line_start).__name__}")
            if line_start is not None:
                normalized.append((kind, pattern, skip, modes, action, after, not_after, indent, extend,
                                   continuation, line_start))
            elif indent is not None or extend is not None or continuation is not None:
                normalized.append((kind, pattern, skip, modes, action, after, not_after, indent, extend,
                                   continuation))
            elif after or not_after:
                normalized.append((kind, pattern, skip, modes, action, after, not_after))
            elif modes or action is not None:
                normalized.append((kind, pattern, skip, modes, action))
            else:
                normalized.append((kind, pattern, skip)) # plain rule stays a triple
        self._rules = normalized
        self._entry_kinds = sorted({rule[0] for rule in normalized if len(rule) > 7 and rule[7] == "entry"})
        self._value_kinds = sorted({rule[0] for rule in normalized if len(rule) > 7 and rule[7] == "value"})
        self._dfa_modes = [str(mode) for mode in _mode_list(dfa_modes, "dfa_modes")]
        self._errors = errors
        self._columns = columns
        # The C++ ctor validates dfa_modes against the interned modes (raising error on
        # an unknown one) and builds the per-mode DFA fast path.
        known = {"default"}
        for entry in normalized:
            if len(entry) > 3:
                known.update(entry[3]) # the rule's in_mode names
        self._insignificant = []
        for mode in _mode_list(insignificant_modes, "insignificant_modes"):
            if mode not in known:
                raise _ValueError(f"insignificant_modes: unknown mode {mode!r}")
            self._insignificant.append(mode)
        self._handle = _compile(normalized, self._dfa_modes, errors, columns, dfa, self._insignificant)

    @property
    def rules(self):
        """The normalized rules: ``(kind, pattern, skip)``, or
        ``(kind, pattern, skip, in_mode, action)`` for rules that use modes, with ``after`` and
        ``not_after`` for predicated ones, ``indent``, ``extend`` and ``continuation`` for
        Level B ones, and ``line_start`` for the rules bound to the start of a line or to past it."""
        return list(self._rules)

    @property
    def insignificant_modes(self):
        """The mode names whose tokens carry no layout structure (Level A)."""
        return list(self._insignificant)

    @property
    def dfa_modes(self):
        """The mode names requested for DFA acceleration (see :attr:`dfa_modes_active`)."""
        return list(self._dfa_modes)

    @property
    def dfa_modes_active(self):
        """The mode names with at least one rule on a DFA.

        In an accelerated mode, a rule the DFA cannot take -- it needs an assertion no DFA
        can represent, or its match is not its longest match -- stays on the regular engine
        beside the DFA (see :meth:`pike_rules`); a mode where no rule can go on one is absent.
        The tokens are the same either way.
        """
        return list(_dfa_modes_active(self._handle))

    def pike_rules(self, mode="default"):
        """The indices (into :attr:`rules`) of the rules of ``mode`` that run on the regular engine.

        Every rule of a mode with no DFA; in an accelerated mode, only the rules its DFA cannot take.

        Raises:
            error: If ``mode`` is not a mode the rules use.
        """
        return list(_pike_rules(self._handle, str(mode)))

    def end_of(self, source, token):
        """Where ``token`` ends in ``source``: the :class:`Position` just past its last byte, counted in
        this lexer's :attr:`column_unit` -- where the scan stood after the token.

        A token carries its start, not its end, so the stream costs nothing more for the callers that
        never ask. A zero-width token (NEWLINE, INDENT, DEDENT from layout, END_OF_INPUT) ends where it
        starts.

        Args:
            source (str | bytes): The text ``token`` was lexed from.
            token (Token): A token this lexer produced from ``source``.

        Returns:
            Position: The position after ``token``.

        Raises:
            ValueError: If ``token``'s lexeme is not the text of ``source`` at its offset.
        """
        if not isinstance(token, Token):
            raise _TypeError(f"token must be a Token, got {type(token).__name__}")
        pos = token.position
        return Position(*_end_of(self._handle, source, token.lexeme, pos.offset, pos.line, pos.column))

    @property
    def column_unit(self):
        """The unit each token's ``position.column`` is counted in: ``"bytes"`` (the
        default), ``"codepoints"``, or ``"utf16"``.

        A :class:`Position` does not carry its unit — this is where the lexer declares it,
        a deliberate one-field trade-off. Read it when a consumer (an editor, an LSP
        server) must interpret a column.
        """
        return _column_unit(self._handle)

    def layout(self, tokens, source=None, tabs="columns"):
        """Insert NEWLINE / INDENT / DEDENT from indentation, mode-aware.

        Uses this lexer's :attr:`insignificant_modes` (Layout Awareness Level A):
        a token in an insignificant mode is passed through without shaping
        indentation, so multi-line brackets / flow collections read as continuation.
        And its rules' ``indent`` roles (Level B): the node past an ``"entry"`` opens
        a block at its column when it is an entry itself or a ``"value"`` follows it
        on its line (YAML's compact ``- key: v``), and with such roles a deeper line
        opens one only as a collection.

        Args:
            tokens (iterable[Token]): An end-of-input-terminated token stream
                (tokenize with ``eof=True``).
            source (str | None): The text ``tokens`` were lexed from; needed by
                ``tabs="python"``.
            tabs (str): ``"columns"`` or ``"python"`` — see :meth:`Layout.apply`.

        Returns:
            list[Token]: The layout-aware tokens (still END_OF_INPUT-terminated).

        Raises:
            error: On a line that dedents to an unknown indentation, or mixes tabs
                and spaces ambiguously under ``tabs="python"`` (``.position``).
        """
        return Layout(self._insignificant, self._entry_kinds, self._value_kinds).apply(tokens, source=source,
                                                                                       tabs=tabs)

    def tokenize(self, text, eof=False):
        """Tokenize ``text`` eagerly into a list.

        Args:
            text (str | bytes): The source to tokenize; each :class:`Token`'s lexeme
                is a ``str`` when ``text`` is ``str``, ``bytes`` when it is ``bytes``.
            eof (bool): Append a terminal :data:`END_OF_INPUT` token at the end.

        Returns:
            list[Token]: Emitted tokens in source order (skip matches omitted).

        Raises:
            error: If some position is matched by no rule (with ``.position``).
        """
        try:
            raw = _tokenize(self._handle, text, bool(eof))
        except error as exc:
            _attach_position(exc, text)
            raise
        return raw  # raw is already a list of C-native Token objects

    def scan(self, text, eof=False):
        """Lazily scan ``text``, yielding one :class:`Token` at a time.

        Unlike :meth:`tokenize`, nothing but the current token is held — the
        parser-friendly access pattern. The returned generator runs the lexer on
        demand; a lexical error surfaces while iterating, only after every token
        before it has been yielded.

        ``scan`` holds the GIL for each one-token step (the parser-friendly access
        pattern); for multi-threaded throughput use :meth:`tokenize`, which releases
        the GIL around the scan of inputs of 4 KB or more.

        Args:
            text (str | bytes): The source to scan; each :class:`Token`'s lexeme is a
                ``str`` when ``text`` is ``str``, ``bytes`` when it is ``bytes``.
            eof (bool): Yield a terminal :data:`END_OF_INPUT` token at the end.

        Yields:
            Token: The next token in source order (skip matches omitted).

        Raises:
            error: If some position is matched by no rule (with ``.position``).
        """
        handle = self._handle
        flag = bool(eof)

        def _iterate():
            try:
                cursor = _scan_start(handle, text, flag)
            except error as exc:
                _attach_position(exc, text)
                raise
            while True:
                try:
                    fields = _scan_next(cursor)
                except error as exc:
                    _attach_position(exc, text)
                    raise
                if fields is None:
                    return
                yield fields  # a C-native Token

        return _iterate()

    def stream(self):
        """A :class:`TokenStream` over this lexer: text fed in pieces, lexed as it arrives.

        Returns:
            TokenStream: A stream at the start of the text.
        """
        return TokenStream(self)


class TokenStream:
    """Text fed in pieces, lexed as it arrives, with exactly the tokens :meth:`Lexer.tokenize`
    gives the whole text: the same munches, modes, positions and errors.

    A token is returned only once no text still to come can change it, which is not "every
    token but the last": a rule ``a[^z]*z`` gives way to one token the moment a ``z`` arrives,
    however many tokens other rules made of the text before it. The stream keeps only the text
    from the first token it has not returned, so memory follows the longest token, not the
    input. Positions are in the whole text, in bytes, as :meth:`Lexer.tokenize` gives them::

        stream = lexer.stream()
        for chunk in chunks:
            for token in stream.feed(chunk):
                use(token)
        for token in stream.finish():
            use(token)

    Every chunk is of the first one's type: ``str`` chunks give ``str`` lexemes, ``bytes``
    chunks ``bytes`` lexemes (and a ``bytes`` chunk may end inside a UTF-8 sequence). A stream
    is one caller's: a piece of 4 KB or more is lexed with the GIL released, as
    :meth:`Lexer.tokenize` lexes a long text, and a second thread that reaches the same stream
    meanwhile is refused with ``RuntimeError``. Separate streams over one lexer run in parallel.

    Args:
        lexer (Lexer): The lexer; the stream keeps it alive.
    """

    __slots__ = ("_stream",)

    def __init__(self, lexer):
        self._stream = _stream_start(lexer._handle)

    def feed(self, chunk):
        """Append ``chunk`` and return the tokens no text still to come can change.

        Args:
            chunk (str | bytes): The next piece of the text, of the first chunk's type.

        Returns:
            list[Token]: The tokens, in source order (skip matches omitted).

        Raises:
            LexError: Where :meth:`Lexer.tokenize` would raise on the whole text, once the text
                decides it (with ``.position`` and ``.context``, and ``.tokens``: those this call
                decided before the error); the stream is then finished.
            error: After :meth:`finish`.
            TypeError: If ``chunk`` is not ``str`` or ``bytes``, or not the first chunk's type.
            RuntimeError: If another thread is feeding or finishing this stream.
        """
        try:
            return _stream_feed(self._stream, chunk)
        except error as exc:
            self._attach(exc)
            raise

    def finish(self):
        """End the text and return the tokens that remain.

        Returns:
            list[Token]: The tokens, in source order (skip matches omitted).

        Raises:
            LexError: Where :meth:`Lexer.tokenize` would raise on the whole text (with ``.tokens``:
                those this call decided before the error).
            error: When called twice.
            RuntimeError: If another thread is feeding or finishing this stream.
        """
        try:
            return _stream_finish(self._stream)
        except error as exc:
            self._attach(exc)
            raise

    @property
    def buffered(self):
        """int: Bytes the stream holds, from the first token not yet returned to the end of what
        was fed."""
        return _stream_buffered(self._stream)

    def _attach(self, exc):
        base, window = _stream_window(self._stream)
        _attach_position(exc, window, base)


class Layout:
    """Inserts NEWLINE / INDENT / DEDENT tokens from a token stream's indentation.

    Indentation-significant languages (Python-like, e.g. SciLang) read structure
    from leading whitespace. Working purely from token positions, :meth:`apply`
    rewrites a flat token stream into a layout-aware one: a :data:`NEWLINE` at each
    logical line end, and :data:`INDENT` / :data:`DEDENT` where the leading (byte)
    column of a line's first token changes. Blank and comment-only lines carry no
    token, so they add no structure.

    With ``insignificant_modes`` (Layout Awareness Level A), a token whose
    :attr:`Token.mode` is listed is passed through without shaping indentation, so a
    multi-line bracket or flow collection reads as line continuation. The default
    (none) is the positional pass. With ``entry_kinds`` and ``value_kinds`` (Layout
    Awareness Level B), the node past an entry on its line opens a block at its column
    when it is an entry itself or a value follows it there, and a deeper line opens
    one only as a collection, as YAML's indentation nests. :meth:`Lexer.layout` wires a
    lexer's own modes and roles.

    The reserved kinds are exposed as :attr:`newline_kind`, :attr:`indent_kind` and
    :attr:`dedent_kind`.
    """

    newline_kind = NEWLINE
    indent_kind = INDENT
    dedent_kind = DEDENT

    def __init__(self, insignificant_modes=(), entry_kinds=(), value_kinds=()):
        self._insignificant = [str(mode) for mode in _mode_list(insignificant_modes, "insignificant_modes")]
        self._entry_kinds = list(entry_kinds)
        self._value_kinds = list(value_kinds)

    def apply(self, tokens, source=None, tabs="columns"):
        """Rewrite ``tokens`` with NEWLINE/INDENT/DEDENT inserted.

        Args:
            tokens (iterable[Token]): An **end-of-input-terminated** token stream —
                tokenize with ``eof=True`` (the terminal :data:`END_OF_INPUT` is
                preserved). Each token's ``kind``, position and ``mode`` are read.
            source (str | None): The text ``tokens`` were lexed from. Only
                ``tabs="python"`` reads it.
            tabs (str): How indentation is measured. ``"columns"`` (the default): a
                tab is one column, like a space. ``"python"``: CPython's rule — tabs
                advance to the next multiple of 8, and a line whose level would differ
                with tabs counted as 1 is refused with "inconsistent use of tabs and
                spaces in indentation"; a form feed resets the measure. Needs ``source``.

        Returns:
            list[Token]: The layout-aware tokens (still END_OF_INPUT-terminated).

        Raises:
            error: On a line that dedents to an indentation no open block used, or
                (``tabs="python"``) mixes tabs and spaces so that its level is
                ambiguous, carrying ``.position`` (no ``.context`` snippet).
            ValueError: On an unknown ``tabs``, ``tabs="python"`` without ``source``,
                or a token whose offset lies beyond ``source``.
        """
        fields = []
        try:
            tokens = iter(tokens)
        except TypeError:
            raise _TypeError(f"tokens must be an iterable of Token, got {type(tokens).__name__}") from None
        for t in tokens:
            if not isinstance(t, Token):
                raise _TypeError(f"tokens must be an iterable of Token, one is {type(t).__name__}")
            if not isinstance(t.lexeme, str):
                raise _TypeError("layout operates on str tokens; got a bytes lexeme — "
                                "tokenize a str source before applying layout")
            fields.append((t.kind, t.lexeme, t.offset, t.line, t.column, t.mode))
        try:
            raw = _layout(fields, self._insignificant, source, tabs, self._entry_kinds, self._value_kinds)
        except error as exc:
            _attach_position(exc)
            raise
        return raw  # a list of C-native Token objects


def tokenize(rules, text, eof=False):
    """Compile ``rules`` and tokenize ``text`` eagerly in one call.

    Args:
        rules (iterable): See :class:`Lexer`.
        text (str): The source to tokenize.
        eof (bool): Append a terminal :data:`END_OF_INPUT` token.

    Returns:
        list[Token]: Emitted tokens in source order.
    """
    return Lexer(rules).tokenize(text, eof=eof)


def scan(rules, text, eof=False):
    """Compile ``rules`` and lazily scan ``text`` in one call.

    Args:
        rules (iterable): See :class:`Lexer`.
        text (str): The source to scan.
        eof (bool): Yield a terminal :data:`END_OF_INPUT` token.

    Yields:
        Token: The next token in source order.
    """
    return Lexer(rules).scan(text, eof=eof)


def layout(tokens, insignificant_modes=(), source=None, tabs="columns", entry_kinds=(), value_kinds=()):
    """Insert NEWLINE/INDENT/DEDENT into ``tokens`` (see :meth:`Layout.apply`).

    Args:
        tokens (iterable[Token]): An end-of-input-terminated token stream.
        insignificant_modes (iterable): Mode names that carry no layout structure
            (Layout Awareness Level A).
        source (str | None): The text ``tokens`` were lexed from (for ``tabs="python"``).
        tabs (str): ``"columns"`` or ``"python"`` (see :meth:`Layout.apply`).
        entry_kinds (iterable[int]), value_kinds (iterable[int]): The kinds of the entry
            and value rules (Layout Awareness Level B, see :class:`Layout`).

    Returns:
        list[Token]: The layout-aware tokens.
    """
    return Layout(insignificant_modes, entry_kinds, value_kinds).apply(tokens, source=source, tabs=tabs)


def get_include():
    """Return the directory to add to a C++ include path for SciLex's headers.

    ``#include <scilex/scilex.hpp>`` resolves against this directory. SciLex is
    header-only and shipped inside the installed package, so a project can
    compile against it located through its Python install. Note that SciLex's
    headers include REAL's, so add ``real.get_include()`` as well.

    Returns:
        str: Absolute path to SciLex's include directory.
    """
    here = os.path.dirname(os.path.abspath(__file__))
    packaged = os.path.join(here, "include")
    if os.path.isdir(os.path.join(packaged, "scilex")):
        return packaged
    return os.path.normpath(os.path.join(here, os.pardir, os.pardir, "include"))


def get_config():
    """Return metadata for embedding the C++ library.

    Returns:
        dict: ``version`` (str), ``include`` (str, see :func:`get_include`), and
        ``cxx_standard`` (str).
    """
    return {
        "version": __version__,
        "include": get_include(),
        "cxx_standard": "c++20",
    }
