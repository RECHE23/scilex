"""The library's exceptions beside :class:`scilex.error`.

Each class is a ``scilex.error`` and the built-in type of its name, so that ``except scilex.error`` takes everything
SciLex raises while ``except ValueError`` still takes what it took (norm Q6). The package and the extension raise them in
place of the built-in types. They stay out of ``scilex.__all__``: ``from scilex import *`` must not replace a caller's
built-ins. ``MemoryError`` passes as it is.
"""

import builtins as _builtins

from scilex._scilex import error

__all__ = ["ValueError", "TypeError", "OverflowError", "RuntimeError"]


class ValueError(error, _builtins.ValueError):
    """An argument outside what the function takes, or a text the lexer, the layout or a grammar refuses."""


class TypeError(error, _builtins.TypeError):
    """An argument of the wrong type."""


class OverflowError(error, _builtins.OverflowError):
    """A number its type cannot hold, such as a token kind past an int."""


class RuntimeError(error, _builtins.RuntimeError):
    """A call out of order, such as a stream fed by two threads at once."""
