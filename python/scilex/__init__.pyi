# Type stubs for the SciLex public API (PEP 561; the marker is py.typed).
import os
from collections.abc import Iterable, Iterator
from typing import Final, Literal, final

from scilex._errors import ValueError as _ValueError

__all__ = [
    "Lexer", "TokenStream", "Token", "Position", "Layout", "tokenize", "scan", "layout", "error",
    "LexerError", "LexError", "LayoutError", "GrammarError", "Grammar", "parse_grammar", "load_grammar", "END_OF_INPUT", "NEWLINE", "INDENT", "DEDENT", "ERROR", "get_include", "get_config",
    "real_version",
]

__version__: str

#: How layout measures indentation (see Layout.apply).
_Tabs = Literal["columns", "python"]

#: Reserved token kinds (see the module docstring).
END_OF_INPUT: Final[int]
NEWLINE: Final[int]
INDENT: Final[int]
DEDENT: Final[int]
ERROR: Final[int]

class error(Exception):
    # Attributes attached by the lexing paths (see _attach_position):
    position: Position
    offset: int
    line: int
    column: int
    context: str

LexerError = error

class LexError(_ValueError):
    # The tokens decided before the error, when a stream's feed or finish raised it (absent from tokenize's).
    tokens: list[Token]
class LayoutError(_ValueError): ...
class GrammarError(_ValueError):
    line: int
    column: int
    cause: str

class Grammar:
    rules: list[_NormRule]
    names: list[str]
    insignificant_modes: list[str]
    def __init__(self, rules: list[_NormRule], names: list[str], insignificant_modes: Iterable[str] = ...) -> None: ...
    def name(self, kind: int) -> str: ...
    def lexer(
        self,
        insignificant_modes: Iterable[str] | None = ...,
        dfa_modes: Iterable[str] = ...,
        errors: Literal["raise", "token"] = ...,
        columns: Literal["bytes", "codepoints", "utf16"] = ...,
        dfa: Literal["auto", "requested"] = ...,
    ) -> Lexer: ...

def parse_grammar(text: str, origin: str = ...) -> Grammar: ...
def load_grammar(path: str | os.PathLike[str]) -> Grammar: ...

#: A mode transition: ("push", mode), ("set", mode), or ("pop",).
_Action = tuple[str, str] | tuple[str]

#: A Level B indentation role: "entry", "key", "value" or "reset".
_IndentRole = Literal["entry", "key", "value", "reset"]

#: A Level B extension: "block" or "lines".
_Extension = Literal["block", "lines"]

#: A rule: (kind, pattern[, skip[, in_mode[, action[, after[, not_after[, indent[, extend[, continuation[,
#: line_start]]]]]]]]]).
#: in_mode is a sequence of mode names the rule is active in; action drives the mode stack (or None); after /
#: not_after the kinds of the previous token the rule is active only after / except after (END_OF_INPUT before
#: the first); indent, extend and continuation are Layout Awareness Level B (None: none); line_start keeps the
#: rule to the start of a line (True) or to past it (False), None to neither.
_Rule = (
    tuple[int, str]
    | tuple[int, str, bool]
    | tuple[int, str, bool, Iterable[str]]
    | tuple[int, str, bool, Iterable[str], _Action | None]
    | tuple[int, str, bool, Iterable[str], _Action | None, Iterable[int] | None]
    | tuple[int, str, bool, Iterable[str], _Action | None, Iterable[int] | None, Iterable[int] | None]
    | tuple[int, str, bool, Iterable[str], _Action | None, Iterable[int] | None, Iterable[int] | None,
            _IndentRole | None]
    | tuple[int, str, bool, Iterable[str], _Action | None, Iterable[int] | None, Iterable[int] | None,
            _IndentRole | None, _Extension | None]
    | tuple[int, str, bool, Iterable[str], _Action | None, Iterable[int] | None, Iterable[int] | None,
            _IndentRole | None, _Extension | None, str | None]
    | tuple[int, str, bool, Iterable[str], _Action | None, Iterable[int] | None, Iterable[int] | None,
            _IndentRole | None, _Extension | None, str | None, bool | None]
)

#: A rule as normalized by Lexer.rules: a plain triple, the modal 5-tuple, with a predicate on the previous
#: token the 7-tuple (…, after, not_after), with Level B the 10-tuple (…, indent, extend, continuation), and bound
#: to the start of a line or to past it the 11-tuple (…, line_start).
_NormRule = (
    tuple[int, str, bool]
    | tuple[int, str, bool, list[str], _Action | None]
    | tuple[int, str, bool, list[str], _Action | None, list[int], list[int]]
    | tuple[int, str, bool, list[str], _Action | None, list[int], list[int], _IndentRole | None,
            _Extension | None, str | None]
    | tuple[int, str, bool, list[str], _Action | None, list[int], list[int], _IndentRole | None,
            _Extension | None, str | None, bool]
)

# Position and Token are extension types that cannot be subclassed.
@final
class Position:
    @property
    def offset(self) -> int: ...
    @property
    def line(self) -> int: ...
    @property
    def column(self) -> int: ...
    def __init__(self, offset: int, line: int, column: int) -> None: ...
    def __repr__(self) -> str: ...
    def __eq__(self, value: object, /) -> bool: ...
    def __hash__(self) -> int: ...

@final
class Token:
    @property
    def kind(self) -> int: ...
    @property
    def lexeme(self) -> str | bytes: ...
    @property
    def position(self) -> Position: ...
    @property
    def mode(self) -> str: ...
    def __init__(self, kind: int, lexeme: str | bytes, position: Position, mode: str = ...) -> None: ...
    @property
    def offset(self) -> int: ...
    @property
    def line(self) -> int: ...
    @property
    def column(self) -> int: ...
    def __repr__(self) -> str: ...
    def __eq__(self, value: object, /) -> bool: ...
    def __hash__(self) -> int: ...

class Lexer:
    def __init__(
        self,
        rules: Iterable[_Rule],
        insignificant_modes: Iterable[str] = ...,
        dfa_modes: Iterable[str] = ...,
        errors: Literal["raise", "token"] = ...,
        columns: Literal["bytes", "codepoints", "utf16"] = ...,
        dfa: Literal["auto", "requested"] = ...,
    ) -> None: ...
    @property
    def column_unit(self) -> Literal["bytes", "codepoints", "utf16"]: ...
    @property
    def rules(self) -> list[_NormRule]: ...
    @property
    def insignificant_modes(self) -> list[str]: ...
    @property
    def dfa_modes(self) -> list[str]: ...
    @property
    def dfa_modes_active(self) -> list[str]: ...
    def pike_rules(self, mode: str = ...) -> list[int]: ...
    def end_of(self, source: str | bytes, token: Token) -> Position: ...
    def tokenize(self, text: str | bytes, eof: bool = ...) -> list[Token]: ...
    def scan(self, text: str | bytes, eof: bool = ...) -> Iterator[Token]: ...
    def stream(self) -> TokenStream: ...
    def layout(self, tokens: Iterable[Token], source: str | None = ..., tabs: _Tabs = ...) -> list[Token]: ...

class TokenStream:
    def __init__(self, lexer: Lexer) -> None: ...
    def feed(self, chunk: str | bytes) -> list[Token]: ...
    def finish(self) -> list[Token]: ...
    @property
    def buffered(self) -> int: ...

class Layout:
    newline_kind: int
    indent_kind: int
    dedent_kind: int
    def __init__(
        self, insignificant_modes: Iterable[str] = ..., entry_kinds: Iterable[int] = ..., value_kinds: Iterable[int] = ...
    ) -> None: ...
    def apply(self, tokens: Iterable[Token], source: str | None = ..., tabs: _Tabs = ...) -> list[Token]: ...

def tokenize(rules: Iterable[_Rule], text: str | bytes, eof: bool = ...) -> list[Token]: ...
def scan(rules: Iterable[_Rule], text: str | bytes, eof: bool = ...) -> Iterator[Token]: ...
def layout(
    tokens: Iterable[Token],
    insignificant_modes: Iterable[str] = ...,
    source: str | None = ...,
    tabs: _Tabs = ...,
    entry_kinds: Iterable[int] = ...,
    value_kinds: Iterable[int] = ...,
) -> list[Token]: ...
def get_include() -> str: ...
def get_config() -> dict[str, str]: ...
def real_version() -> str: ...
