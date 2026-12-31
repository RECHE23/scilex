"""Unit tests for the SciLex Python binding."""
import os
import unittest

import scilex

import _realpin  # noqa: F401 - stale-REAL guard runs at import


def sample_lexer():
    return scilex.Lexer([
        (0, r"\s+", True),                      # whitespace, skipped
        (1, r"[0-9]+", False),                  # number
        (2, r"[A-Za-z_][A-Za-z0-9_]*", False),  # identifier
        (3, r"\+", False),                      # plus
    ])


class TokenizeTests(unittest.TestCase):
    def test_kinds_and_lexemes(self):
        tokens = sample_lexer().tokenize("foo + 42")
        self.assertEqual([(t.kind, t.lexeme) for t in tokens],
                         [(2, "foo"), (3, "+"), (1, "42")])

    def test_skips_whitespace_and_tracks_byte_positions(self):
        tokens = sample_lexer().tokenize("a  bb")
        self.assertEqual([(t.lexeme, t.offset, t.column) for t in tokens],
                         [("a", 0, 1), ("bb", 3, 4)])

    def test_tracks_lines(self):
        tokens = sample_lexer().tokenize("a\nb")
        self.assertEqual([(t.lexeme, t.line) for t in tokens], [("a", 1), ("b", 2)])

    def test_two_arg_rule_defaults_skip_to_false(self):
        tokens = scilex.Lexer([(1, r"[0-9]+")]).tokenize("42")
        self.assertEqual(tokens[0].kind, 1)

    def test_unicode_lexeme_round_trips(self):
        lexer = scilex.Lexer([(1, r"\S+", False), (0, r"\s+", True)])
        self.assertEqual([t.lexeme for t in lexer.tokenize("café ok")], ["café", "ok"])

    def test_module_level_tokenize(self):
        tokens = scilex.tokenize([(1, r"[0-9]+", False)], "123")
        self.assertEqual(tokens[0].lexeme, "123")

    def test_rules_property_round_trips(self):
        self.assertEqual(scilex.Lexer([(7, r"x")]).rules, [(7, "x", False)])


class ErrorTests(unittest.TestCase):
    def test_unlexable_input_raises(self):
        with self.assertRaises(scilex.error):
            scilex.Lexer([(1, r"[0-9]+", False)]).tokenize("abc")

    def test_invalid_pattern_raises(self):
        with self.assertRaises(scilex.error):
            scilex.Lexer([(1, r"[", False)])


class LibraryErrorTests(unittest.TestCase):
    """Norm Q6: whatever SciLex raises is a scilex.error and the built-in type of its kind (MemoryError aside)."""

    def assertBoth(self, builtin, call, *args, **kwargs):
        with self.assertRaises(scilex.error) as caught:
            call(*args, **kwargs)
        self.assertIsInstance(caught.exception, builtin)
        return caught.exception

    def test_what_the_package_raises(self):
        self.assertBoth(TypeError, scilex.Lexer, [("x", r"a", False)])           # a kind that is no int
        self.assertBoth(ValueError, scilex.Lexer, [(1, r"a", False)], dfa="eager")
        self.assertBoth(TypeError, scilex.Lexer, [(1, r"a", False)], insignificant_modes="m")
        self.assertBoth(ValueError, scilex.Lexer, [(1, r"a", False)], insignificant_modes=["nowhere"])
        self.assertBoth(OverflowError, scilex.Lexer, [(2 ** 40, r"a", False)])  # CPython's own, before
        scilex.Lexer([(2 ** 31 - 1, r"a", False)])                                # the largest int is a kind
        # Arguments of the wrong shape: CPython's TypeError, IndexError or AttributeError, before.
        self.assertBoth(TypeError, scilex.Lexer, 5)
        self.assertBoth(TypeError, scilex.Lexer, [5])
        self.assertBoth(TypeError, scilex.Lexer, ["ab"])
        self.assertBoth(TypeError, scilex.Lexer, [(1,)])
        self.assertBoth(TypeError, scilex.Lexer, [(1, r"a", False, 5)])         # in_mode
        self.assertBoth(TypeError, scilex.parse_grammar, 5)
        self.assertBoth(TypeError, scilex.Layout().apply, 5)
        self.assertBoth(TypeError, scilex.Layout().apply, [5])
        self.assertBoth(TypeError, sample_lexer().end_of, "1", 5)

    def test_what_the_lexer_raises(self):
        # The C++ library's refusals: a reserved kind is a std::invalid_argument there, a ValueError here.
        self.assertBoth(ValueError, scilex.Lexer, [(scilex.END_OF_INPUT, r"a", False)])
        lexer = sample_lexer()
        self.assertBoth(ValueError, lexer.tokenize, "1 + @")                     # a LexError
        self.assertIsInstance(self.assertBoth(ValueError, lexer.tokenize, "@"), scilex.LexError)
        self.assertBoth(TypeError, lexer.tokenize, 12)

    def test_what_the_layout_and_the_grammar_raise(self):
        lines = scilex.Lexer([(1, r"[a-z]+", False), (0, r"\s+", True)])
        error = self.assertBoth(ValueError, scilex.Layout().apply, lines.tokenize("a\n    b\n  c", eof=True))
        self.assertIsInstance(error, scilex.LayoutError)
        self.assertIsInstance(self.assertBoth(ValueError, scilex.parse_grammar, ""), scilex.GrammarError)

    def test_what_a_stream_raises(self):
        stream = sample_lexer().stream()
        stream.feed("1 + ")
        self.assertBoth(TypeError, stream.feed, b"2")                            # bytes after str

    def test_the_classes_pickle(self):
        import pickle

        from scilex import _errors
        for name in _errors.__all__:
            cls = getattr(_errors, name)
            copy = pickle.loads(pickle.dumps(cls("refused")))
            self.assertIs(type(copy), cls)
            self.assertEqual(str(copy), "refused")

    def test_star_import_keeps_the_builtins(self):
        names = {}
        exec("from scilex import *", names)
        for name in ("ValueError", "TypeError", "OverflowError", "RuntimeError"):
            self.assertNotIn(name, names)


class PackagingTests(unittest.TestCase):
    def test_get_include_locates_headers(self):
        include = scilex.get_include()
        self.assertTrue(os.path.isfile(os.path.join(include, "scilex", "scilex.hpp")))
        # Every header the umbrella reaches is there, the subdirectories' too (core/error.hpp).
        self.assertTrue(os.path.isfile(os.path.join(include, "scilex", "core", "error.hpp")))

    def test_the_extension_is_the_package_version(self):
        # The import refuses an extension of another version (a stale in-place build); this one passed.
        self.assertEqual(scilex._extension_version(), scilex.__version__)

    def test_get_config(self):
        config = scilex.get_config()
        self.assertEqual(config["cxx_standard"], "c++20")
        self.assertEqual(config["version"], scilex.__version__)
        self.assertEqual(config["include"], scilex.get_include())

    def test_end_of_input_constant(self):
        self.assertEqual(scilex.END_OF_INPUT, -(2 ** 31))


class ScanTests(unittest.TestCase):
    def test_scan_matches_tokenize(self):
        lexer = sample_lexer()
        self.assertEqual(list(lexer.scan("foo + 42")), lexer.tokenize("foo + 42"))

    def test_scan_is_a_lazy_generator(self):
        import types
        gen = sample_lexer().scan("a b c")
        self.assertIsInstance(gen, types.GeneratorType)
        self.assertEqual(next(gen).lexeme, "a")  # produced on demand, before the rest

    def test_scan_empty_input_yields_nothing(self):
        self.assertEqual(list(sample_lexer().scan("")), [])

    def test_scan_round_trips_unicode(self):
        lexer = scilex.Lexer([(1, r"\S+", False), (0, r"\s+", True)])
        self.assertEqual([t.lexeme for t in lexer.scan("café ok")], ["café", "ok"])

    def test_module_level_scan(self):
        tokens = list(scilex.scan([(1, r"[0-9]+", False)], "123"))
        self.assertEqual(tokens[0].lexeme, "123")


class EofTests(unittest.TestCase):
    def test_tokenize_eof_appends_end_of_input(self):
        tokens = sample_lexer().tokenize("42", eof=True)
        self.assertEqual(tokens[-1].kind, scilex.END_OF_INPUT)

    def test_tokenize_default_omits_eof(self):
        tokens = sample_lexer().tokenize("42")
        self.assertTrue(all(t.kind != scilex.END_OF_INPUT for t in tokens))

    def test_scan_eof_appends_end_of_input(self):
        tokens = list(sample_lexer().scan("42", eof=True))
        self.assertEqual(tokens[-1].kind, scilex.END_OF_INPUT)

    def test_eof_token_sits_at_the_end_position(self):
        eof = sample_lexer().tokenize("ab", eof=True)[-1]
        self.assertEqual(eof.kind, scilex.END_OF_INPUT)
        self.assertEqual(eof.offset, 2)   # past "ab"
        self.assertEqual(eof.lexeme, "")  # empty lexeme at the end

    def test_scan_eof_on_empty_input_yields_only_eof(self):
        tokens = list(sample_lexer().scan("", eof=True))
        self.assertEqual([t.kind for t in tokens], [scilex.END_OF_INPUT])

    def test_module_level_tokenize_eof(self):
        tokens = scilex.tokenize([(1, r"[0-9]+", False)], "1", eof=True)
        self.assertEqual(tokens[-1].kind, scilex.END_OF_INPUT)


class TokenStructureTests(unittest.TestCase):
    def test_token_has_a_structured_position(self):
        token = sample_lexer().tokenize("ab")[0]
        self.assertIsInstance(token.position, scilex.Position)
        self.assertEqual((token.position.offset, token.position.line, token.position.column),
                         (0, 1, 1))

    def test_offset_line_column_are_position_shortcuts(self):
        token = sample_lexer().tokenize("\nab")[0]  # leading newline is skipped whitespace
        self.assertEqual((token.offset, token.line, token.column), (1, 2, 1))
        self.assertEqual((token.offset, token.line, token.column),
                         (token.position.offset, token.position.line, token.position.column))

    def test_token_repr_shows_kind_lexeme_and_place(self):
        text = repr(sample_lexer().tokenize("foo")[0])
        self.assertIn("kind=2", text)
        self.assertIn("'foo'", text)
        self.assertIn("line=1", text)

    def test_token_equality_and_hash(self):
        first = sample_lexer().tokenize("foo")[0]
        second = sample_lexer().tokenize("foo")[0]
        self.assertEqual(first, second)
        self.assertEqual(hash(first), hash(second))
        self.assertNotEqual(first, sample_lexer().tokenize("bar")[0])

    def test_token_refuses_a_lexeme_or_position_of_another_type(self):
        position = scilex.Position(0, 1, 1)
        self.assertEqual(scilex.Token(1, b"x", position).lexeme, b"x")
        with self.assertRaises(TypeError):
            scilex.Token(1, "x", "notpos")
        with self.assertRaises(TypeError):
            scilex.Token(1, ["x"], position)

    def test_a_rule_kind_is_an_int_and_not_reserved(self):
        for kind in (1.7, "3", None):
            with self.assertRaises(TypeError):
                scilex.Lexer([(kind, "a")])
        for kind in (scilex.END_OF_INPUT, scilex.NEWLINE, scilex.ERROR):
            with self.assertRaises(scilex.error):
                scilex.Lexer([(kind, "a")])
        self.assertEqual(scilex.Lexer([(scilex.ERROR + 1, "a")]).tokenize("a")[0].kind, scilex.ERROR + 1)

    def test_position_repr_equality_and_hash(self):
        position = scilex.Position(7, 2, 3)
        self.assertEqual(position, scilex.Position(7, 2, 3))
        self.assertNotEqual(position, scilex.Position(0, 1, 1))
        self.assertEqual(hash(position), hash(scilex.Position(7, 2, 3)))
        self.assertIn("line=2", repr(position))


class PositionedErrorTests(unittest.TestCase):
    def test_tokenize_error_carries_position(self):
        with self.assertRaises(scilex.error) as caught:
            sample_lexer().tokenize("foo @")
        error = caught.exception
        self.assertIsInstance(error.position, scilex.Position)
        self.assertEqual(error.position.offset, 4)  # '@' is the 5th byte
        self.assertEqual(error.position.column, 5)
        self.assertEqual(error.offset, 4)           # raw shortcuts present too

    def test_error_position_tracks_lines(self):
        with self.assertRaises(scilex.error) as caught:
            sample_lexer().tokenize("a\n@")
        self.assertEqual((caught.exception.position.line, caught.exception.position.column), (2, 1))

    def test_scan_raises_only_after_valid_tokens(self):
        gen = sample_lexer().scan("foo @")
        self.assertEqual(next(gen).lexeme, "foo")  # the valid token is yielded first
        with self.assertRaises(scilex.error) as caught:
            next(gen)
        self.assertEqual(caught.exception.position.offset, 4)

    def test_lexer_error_is_an_alias(self):
        self.assertIs(scilex.LexerError, scilex.error)
        with self.assertRaises(scilex.LexerError):
            sample_lexer().tokenize("@")


def layout_lexer():
    # Indentation-significant sample: words, a colon, '#' line comments; all
    # whitespace skipped, so layout reconstructs structure from token positions.
    return scilex.Lexer([
        (0, r"\s+", True),       # whitespace (incl. newlines), skipped
        (3, r"#[^\n]*", True),   # line comment, skipped
        (2, r":", False),        # colon
        (1, r"\w+", False),      # word
    ])


def layout_kinds(text):
    laid = scilex.Layout().apply(layout_lexer().tokenize(text, eof=True))
    return [t.kind for t in laid]


class LayoutKindTests(unittest.TestCase):
    def test_reserved_kinds_are_int_min_plus_offsets(self):
        self.assertEqual(scilex.NEWLINE, -(2 ** 31) + 1)
        self.assertEqual(scilex.INDENT, -(2 ** 31) + 2)
        self.assertEqual(scilex.DEDENT, -(2 ** 31) + 3)

    def test_layout_exposes_the_kinds(self):
        self.assertEqual(scilex.Layout.newline_kind, scilex.NEWLINE)
        self.assertEqual(scilex.Layout.indent_kind, scilex.INDENT)
        self.assertEqual(scilex.Layout.dedent_kind, scilex.DEDENT)


class LayoutTests(unittest.TestCase):
    def test_basic_indent_and_dedent(self):
        # if x:
        #     a
        #     b
        # c
        nl, ind, ded, eof = scilex.NEWLINE, scilex.INDENT, scilex.DEDENT, scilex.END_OF_INPUT
        self.assertEqual(
            layout_kinds("if x:\n    a\n    b\nc"),
            [1, 1, 2, nl, ind, 1, nl, 1, nl, ded, 1, nl, eof],
        )

    def test_trailing_block_is_closed_at_eof(self):
        # A block still open at end-of-file is closed by a DEDENT before the terminal token.
        nl, ind, ded, eof = scilex.NEWLINE, scilex.INDENT, scilex.DEDENT, scilex.END_OF_INPUT
        self.assertEqual(layout_kinds("a\n    b"), [1, nl, ind, 1, nl, ded, eof])

    def test_comment_only_lines_add_no_structure(self):
        # The middle line has only a (skipped) comment: no token, so no NEWLINE for it.
        nl, eof = scilex.NEWLINE, scilex.END_OF_INPUT
        self.assertEqual(layout_kinds("a\n# just a comment\nb"), [1, nl, 1, nl, eof])

    def test_nested_indentation(self):
        nl, ind, ded, eof = scilex.NEWLINE, scilex.INDENT, scilex.DEDENT, scilex.END_OF_INPUT
        self.assertEqual(
            layout_kinds("a\n  b\n    c\nd"),
            [1, nl, ind, 1, nl, ind, 1, nl, ded, ded, 1, nl, eof],
        )

    def test_original_tokens_are_preserved(self):
        laid = scilex.Layout().apply(layout_lexer().tokenize("if x:\n    a", eof=True))
        words = [(t.lexeme, t.line, t.column) for t in laid if t.kind == 1]
        self.assertEqual(words, [("if", 1, 1), ("x", 1, 4), ("a", 2, 5)])

    def test_synthetic_tokens_have_empty_lexeme(self):
        laid = scilex.Layout().apply(layout_lexer().tokenize("a\n    b", eof=True))
        synthetic = {scilex.NEWLINE, scilex.INDENT, scilex.DEDENT}
        self.assertTrue(all(t.lexeme == "" for t in laid if t.kind in synthetic))

    def test_empty_input_yields_only_eof(self):
        laid = scilex.Layout().apply(layout_lexer().tokenize("", eof=True))
        self.assertEqual([t.kind for t in laid], [scilex.END_OF_INPUT])

    def test_inconsistent_dedent_raises_with_position(self):
        # 'b' dedents to column 3, which matches neither the outer (0) nor inner (4) level.
        with self.assertRaises(scilex.error) as caught:
            scilex.Layout().apply(layout_lexer().tokenize("if x:\n    a\n  b", eof=True))
        self.assertEqual(caught.exception.position.line, 3)
        self.assertEqual(caught.exception.position.column, 3)

    def test_module_level_layout(self):
        nl, eof = scilex.NEWLINE, scilex.END_OF_INPUT
        laid = scilex.layout(layout_lexer().tokenize("a\nb", eof=True))
        self.assertEqual([t.kind for t in laid], [1, nl, 1, nl, eof])


class ErrorContextTests(unittest.TestCase):
    def test_lexing_error_carries_context(self):
        with self.assertRaises(scilex.error) as caught:
            sample_lexer().tokenize("foo @ bar")
        exc = caught.exception
        self.assertEqual(exc.context, "foo ‹@› bar")  # byte fenced in ‹ ›
        self.assertIn("line 1, column 5", str(exc))
        self.assertIn("‹@›", str(exc))

    def test_context_at_start_of_input(self):
        with self.assertRaises(scilex.error) as caught:
            sample_lexer().tokenize("@x")
        self.assertEqual(caught.exception.context, "‹@›x")  # empty left window

    def test_context_clamps_the_window(self):
        with self.assertRaises(scilex.error) as caught:
            sample_lexer().tokenize("abcdefghijklmnop@")
        # ~8 bytes of left context are kept before the marked byte, then nothing right
        self.assertEqual(caught.exception.context, "ijklmnop‹@›")

    def test_context_survives_a_multibyte_boundary(self):
        # The error sits on 'é' (a 2-byte UTF-8 lead): byte-slicing the window must not
        # crash — a split codepoint decodes to the replacement character.
        lexer = scilex.Lexer([(0, r"\s+", True), (1, r"[a-z]+", False)])
        with self.assertRaises(scilex.error) as caught:
            lexer.tokenize("café")
        exc = caught.exception
        self.assertEqual(exc.position.offset, 3)   # the 'é' lead byte
        self.assertEqual(exc.context, "caf‹é›")    # the whole codepoint is fenced

    def test_context_never_cuts_a_valid_codepoint(self):
        # The right window edge falls inside a two-byte codepoint and moves back before it, and
        # the offending codepoint is fenced whole.
        lexer = scilex.Lexer([(0, r"\s+", True), (1, r"[a-z]+", False)])
        with self.assertRaises(scilex.error) as caught:
            lexer.tokenize("ab пxривет")
        self.assertEqual(caught.exception.context, "ab ‹п›xрив")  # 8 bytes on would end inside 'е'
        self.assertNotIn("\ufffd", str(caught.exception))

    def test_context_window_starts_on_a_codepoint(self):
        # 8 bytes back from '@' land on the second byte of a three-byte '€'; the window
        # starts at the next codepoint instead.
        lexer = scilex.Lexer([(1, r"€+", False)])
        with self.assertRaises(scilex.error) as caught:
            lexer.tokenize("€€€€@")
        self.assertEqual(caught.exception.context, "€€‹@›")

    def test_context_fences_one_invalid_byte(self):
        # A byte that starts no valid sequence is fenced alone and shown as U+FFFD.
        lexer = scilex.Lexer([(0, r"\s+", True), (1, r"[a-z]+", False)])
        with self.assertRaises(scilex.error) as caught:
            lexer.tokenize(b"ab\xd0x")
        self.assertEqual(caught.exception.context, "ab‹\ufffd›x")

    def test_context_in_eof_mode(self):
        with self.assertRaises(scilex.error) as caught:
            sample_lexer().tokenize("foo @", eof=True)
        self.assertIn("‹@›", caught.exception.context)

    def test_scan_error_carries_context(self):
        gen = sample_lexer().scan("foo @")
        self.assertEqual(next(gen).lexeme, "foo")   # valid token first
        with self.assertRaises(scilex.error) as caught:
            next(gen)
        self.assertIn("‹@›", caught.exception.context)

    def test_layout_error_has_position_but_no_context(self):
        # Layout.apply receives tokens, not the source, so a layout error carries a
        # position but no context snippet (the documented limitation).
        with self.assertRaises(scilex.error) as caught:
            scilex.Layout().apply(layout_lexer().tokenize("if x:\n    a\n  b", eof=True))
        self.assertEqual(caught.exception.position.line, 3)
        self.assertIsNone(getattr(caught.exception, "context", None))


# f-string grammar kinds (mirrors examples/fstring.hpp).
_WS, _IDENT, _NUM, _OP, _OPEN, _TEXT, _CLOSE, _LB, _RB = range(9)


def fstring_lexer():
    """A Python-style f-string lexer over default / fstr / interp modes."""
    code = ["default", "interp"]  # code rules are shared by top level and interps
    return scilex.Lexer([
        (_WS, r"\s+", True, code),
        (_IDENT, r"[A-Za-z_][A-Za-z0-9_]*", False, code),
        (_NUM, r"[0-9]+(\.[0-9]+)?", False, code),
        (_OP, r"[-+*/%=<>!&|^,.:;()]+", False, code),
        (_OPEN, r'f"', False, code, ("push", "fstr")),
        (_TEXT, r'\{\{|\}\}|[^{}"]+', False, ["fstr"]),
        (_LB, r"\{", False, ["fstr", "interp"], ("push", "interp")),  # nests: brace depth
        (_CLOSE, r'"', False, ["fstr"], ("pop",)),
        (_RB, r"\}", False, ["interp"], ("pop",)),
    ])


class ModeTests(unittest.TestCase):
    def test_three_tuple_rule_stays_valid(self):
        # Backward compat: a plain (kind, pattern, skip) rule needs no mode fields.
        lexer = scilex.Lexer([(0, r"\s+", True), (1, r"[a-z]+", False)])
        self.assertEqual([t.kind for t in lexer.tokenize("ab cd")], [1, 1])

    def test_canonical_fstring_flow(self):
        toks = fstring_lexer().tokenize('f"a{x}b"')
        self.assertEqual([t.kind for t in toks],
                         [_OPEN, _TEXT, _LB, _IDENT, _RB, _TEXT, _CLOSE])
        self.assertEqual(toks[3].lexeme, "x")  # x lexed by the SAME code IDENT rule

    def test_nesting_via_the_stack(self):
        # Same " and { delimiters, disambiguated only by the mode stack.
        toks = fstring_lexer().tokenize('f"{f"{x}"}"')
        self.assertEqual([t.kind for t in toks],
                         [_OPEN, _LB, _OPEN, _LB, _IDENT, _RB, _CLOSE, _RB, _CLOSE])

    def test_escaped_braces_munch_whole(self):
        toks = fstring_lexer().tokenize('f"{{x}}"')
        self.assertEqual([(t.kind, t.lexeme) for t in toks],
                         [(_OPEN, 'f"'), (_TEXT, "{{"), (_TEXT, "x"), (_TEXT, "}}"), (_CLOSE, '"')])

    def test_dict_nested_in_interpolation(self):
        # Brace depth via the stack: a dict { } inside an interpolation nests
        # another interp level, so the interpolation ends at the matching }.
        toks = fstring_lexer().tokenize('f"{ {x} }"')
        self.assertEqual([t.kind for t in toks],
                         [_OPEN, _LB, _LB, _IDENT, _RB, _RB, _CLOSE])

    def test_triple_quote_spans_newlines(self):
        # A dotall + lazy regex makes a triple-quoted string a single token, even
        # across newlines (the f-string sibling feature, regex not modes).
        lexer = scilex.Lexer([(0, r'(?s)""".*?"""', False), (1, r"\s+", True)])
        toks = lexer.tokenize('"""line1\nline2"""')
        self.assertEqual(len(toks), 1)
        self.assertEqual(toks[0].lexeme, '"""line1\nline2"""')

    def test_code_rules_are_shared_with_interpolations(self):
        # The NUMBER rule (a code rule) lexes inside an interpolation, unduplicated.
        toks = fstring_lexer().tokenize('f"a{1}b"')
        self.assertEqual([t.kind for t in toks],
                         [_OPEN, _TEXT, _LB, _NUM, _RB, _TEXT, _CLOSE])

    def test_unterminated_mode_reports_opening(self):
        with self.assertRaises(scilex.error) as caught:
            fstring_lexer().tokenize('f"abc')  # never closed (#3)
        self.assertEqual(caught.exception.position.offset, 0)

    def test_pop_at_root_raises(self):
        # A pop active in the default (root) mode has nothing to leave (#2).
        lexer = scilex.Lexer([(0, r"[a-z]+", False), (1, r"\)", False, [], ("pop",))])
        with self.assertRaises(scilex.error) as caught:
            lexer.tokenize("a)")
        self.assertEqual(caught.exception.position.offset, 1)

    def test_no_rule_in_mode_raises(self):
        # In 'num' only digits match; a letter there matches no active rule (#1).
        lexer = scilex.Lexer([(0, r"#", False, [], ("push", "num")),
                              (1, r"[0-9]+", False, ["num"])])
        with self.assertRaises(scilex.error) as caught:
            lexer.tokenize("#a")
        self.assertEqual(caught.exception.position.offset, 1)

    def test_scan_matches_tokenize_for_modes(self):
        # The lazy scan path threads the same per-scan mode stack as tokenize.
        lexer = fstring_lexer()
        source = 'f"a{x + 1}b"'
        self.assertEqual([t.kind for t in lexer.scan(source)],
                         [t.kind for t in lexer.tokenize(source)])

    def test_modal_rules_property_shape(self):
        lexer = fstring_lexer()
        self.assertEqual(lexer.rules[_WS][0:3], (_WS, r"\s+", True))
        self.assertEqual(lexer.rules[7], (_CLOSE, '"', False, ["fstr"], ("pop",)))

    def test_bare_str_in_mode_rejected(self):
        with self.assertRaises(TypeError):
            scilex.Lexer([(0, r"a", False, "default")])

    def test_unknown_action_rejected(self):
        with self.assertRaises(ValueError):
            scilex.Lexer([(0, r"a", False, ["m"], ("jump", "m"))])

    def test_push_without_target_rejected(self):
        with self.assertRaises(TypeError):
            scilex.Lexer([(0, r"a", False, [], ("push",))])

    def test_transition_into_empty_mode_rejected(self):
        # No rule lives in 'ghost', so the C++ builder refuses the grammar.
        with self.assertRaises(scilex.error):
            scilex.Lexer([(0, r"a", False, [], ("push", "ghost"))])


# XML grammar kinds (mirrors examples/xml.hpp): content is the default mode.
(_X_TEXT, _X_ENTITY, _X_COMMENT, _X_CDATA, _X_TAGOPEN, _X_CLOSEOPEN,
 _X_NAME, _X_EQ, _X_ATTR, _X_TAGCLOSE, _X_SELFCLOSE, _X_WS) = range(12)


def xml_lexer():
    """A shallow content<->tag XML lexer; content is the default (root) mode."""
    return scilex.Lexer([
        (_X_COMMENT, r"(?s)<!--.*?-->", False),                       # one token (inner < literal)
        (_X_CDATA, r"(?s)<!\[CDATA\[.*?\]\]>", False),                # one token (inner < & literal)
        (_X_CLOSEOPEN, r"</", False, [], ("push", "tag")),
        (_X_TAGOPEN, r"<", False, [], ("push", "tag")),
        (_X_ENTITY, r"&[A-Za-z#][A-Za-z0-9]*;", False),
        (_X_TEXT, r"[^<&]+", False),
        (_X_WS, r"\s+", True, ["tag"]),
        (_X_NAME, r"[A-Za-z_:][A-Za-z0-9_:.-]*", False, ["tag"]),
        (_X_EQ, r"=", False, ["tag"]),
        (_X_ATTR, r'"[^"]*"', False, ["tag"]),
        (_X_SELFCLOSE, r"/>", False, ["tag"], ("pop",)),
        (_X_TAGCLOSE, r">", False, ["tag"], ("pop",)),
    ])


class XmlModeTests(unittest.TestCase):
    def test_element_attr_content(self):
        toks = xml_lexer().tokenize('<a x="1">hi</a>')
        self.assertEqual([t.kind for t in toks],
                         [_X_TAGOPEN, _X_NAME, _X_NAME, _X_EQ, _X_ATTR, _X_TAGCLOSE,
                          _X_TEXT, _X_CLOSEOPEN, _X_NAME, _X_TAGCLOSE])

    def test_cdata_is_one_opaque_token(self):
        # The inner <raw>, &, </x> are all swallowed — not a tag, not an entity.
        toks = xml_lexer().tokenize('<![CDATA[ <raw> & </x> ]]>')
        self.assertEqual(len(toks), 1)
        self.assertEqual(toks[0].kind, _X_CDATA)
        self.assertIn("<raw>", toks[0].lexeme)

    def test_comment_is_one_token(self):
        self.assertEqual([t.kind for t in xml_lexer().tokenize("<!-- hi -->")], [_X_COMMENT])

    def test_entity_between_text(self):
        self.assertEqual([t.kind for t in xml_lexer().tokenize("a &amp; b")],
                         [_X_TEXT, _X_ENTITY, _X_TEXT])

    def test_nesting_cycles_content_and_tag(self):
        # Shallow modes: element nesting is content<->tag cycles, not stack depth.
        toks = xml_lexer().tokenize("<a><b/></a>")
        self.assertEqual([t.kind for t in toks],
                         [_X_TAGOPEN, _X_NAME, _X_TAGCLOSE, _X_TAGOPEN, _X_NAME, _X_SELFCLOSE,
                          _X_CLOSEOPEN, _X_NAME, _X_TAGCLOSE])

    def test_unterminated_tag_reports_opening(self):
        with self.assertRaises(scilex.error) as caught:
            xml_lexer().tokenize("<a")
        self.assertEqual(caught.exception.position.offset, 0)


# YAML grammar kinds (mirrors examples/yaml.hpp): block is the default mode.
(_Y_WS, _Y_COMMENT, _Y_ANCHOR, _Y_ALIAS, _Y_TAG, _Y_DQ, _Y_SQ, _Y_SCALAR,
 _Y_COLON, _Y_DASH, _Y_COMMA, _Y_FOPEN, _Y_FCLOSE) = range(13)


def yaml_lexer():
    """A YAML-ish block/flow lexer; block is the default (root) mode."""
    both = ["default", "flow"]  # active in block AND flow (the "default" name = root)
    return scilex.Lexer([
        (_Y_WS, r"\s+", True, both),
        (_Y_FOPEN, r"[{[]", False, both, ("push", "flow")),
        (_Y_DQ, r'"(\\.|[^"\\])*"', False, both),
        (_Y_SQ, r"'([^']|'')*'", False, both),
        (_Y_COLON, r":", False, both),
        (_Y_COMMENT, r"#.*", True),
        (_Y_ANCHOR, r"&[A-Za-z0-9_-]+", False),
        (_Y_ALIAS, r"\*[A-Za-z0-9_-]+", False),
        (_Y_TAG, r"![A-Za-z0-9_/-]*", False),
        (_Y_DASH, r"-", False),
        (_Y_SCALAR, r"[^\s#&*!\"'{\[:][^\s#:{\[]*", False),
        (_Y_FCLOSE, r"[}\]]", False, ["flow"], ("pop",)),
        (_Y_COMMA, r",", False, ["flow"]),
        (_Y_SCALAR, r"[^\s#&*!\"'{}\[\]:,][^\s#:{}\[\],]*", False, ["flow"]),
    ], insignificant_modes=["flow"])  # Layout Awareness Level A: flow adds no layout


def bracket_lexer():
    """A minimal Python-ish lexer with a layout-insignificant bracket mode."""
    code = ["default", "bracket"]
    return scilex.Lexer([
        (0, r"\s+", True, code),
        (1, r"[A-Za-z_]\w*", False, code),
        (2, r",", False, code),
        (3, r"\(", False, code, ("push", "bracket")),
        (4, r"\)", False, ["bracket"], ("pop",)),
    ], insignificant_modes=["bracket"])


class YamlModeTests(unittest.TestCase):
    def test_mapping(self):
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("key: value")],
                         [_Y_SCALAR, _Y_COLON, _Y_SCALAR])

    def test_flow_sequence(self):
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("[1, 2, 3]")],
                         [_Y_FOPEN, _Y_SCALAR, _Y_COMMA, _Y_SCALAR, _Y_COMMA, _Y_SCALAR, _Y_FCLOSE])

    def test_flow_nests_via_the_stack(self):
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("{a: [1, 2]}")],
                         [_Y_FOPEN, _Y_SCALAR, _Y_COLON, _Y_FOPEN, _Y_SCALAR, _Y_COMMA, _Y_SCALAR,
                          _Y_FCLOSE, _Y_FCLOSE])

    def test_comment_skipped(self):
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("v # tail")], [_Y_SCALAR])

    def test_anchor_and_alias(self):
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("&a x")], [_Y_ANCHOR, _Y_SCALAR])
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("*a")], [_Y_ALIAS])

    def test_single_quote_escape(self):
        toks = yaml_lexer().tokenize("'it''s'")
        self.assertEqual(len(toks), 1)
        self.assertEqual(toks[0].kind, _Y_SQ)
        self.assertEqual(toks[0].lexeme, "'it''s'")

    def test_dash_munch_approximation(self):
        # REAL's DFA takes no lookahead: '- x' is a sequence dash + item, '-5' is a scalar
        # (munch beats the dash), '-' alone is a dash. The documented approximation.
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("- x")], [_Y_DASH, _Y_SCALAR])
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("-5")], [_Y_SCALAR])
        self.assertEqual([t.kind for t in yaml_lexer().tokenize("-")], [_Y_DASH])

    def test_block_layout_is_balanced(self):
        # A nested block mapping yields balanced INDENT/DEDENT via the layout pass.
        laid = scilex.layout(yaml_lexer().tokenize("a:\n  b: 1\n", eof=True))
        depth = 0
        indents = 0
        for tok in laid:
            depth += (tok.kind == scilex.INDENT) - (tok.kind == scilex.DEDENT)
            indents += tok.kind == scilex.INDENT
        self.assertGreater(indents, 0)
        self.assertEqual(depth, 0)


class LayoutAwarenessTests(unittest.TestCase):
    def test_tokens_carry_their_mode(self):
        # Provenance: each token's .mode is the mode it was lexed in.
        toks = fstring_lexer().tokenize('f"a{x}"')
        self.assertEqual(toks[0].mode, "default")    # the f" opener, lexed in code
        modes = {t.mode for t in toks}
        self.assertIn("fstr", modes)                 # the body
        self.assertIn("interp", modes)               # the interpolation

    def test_mode_is_part_of_token_identity(self):
        base = (1, "x", scilex.Position(0, 1, 1))
        a = scilex.Token(*base, "default")
        b = scilex.Token(*base, "interp")
        same = scilex.Token(*base, "default")
        self.assertNotEqual(a, b)                    # .mode distinguishes them
        self.assertEqual(a, same)
        self.assertEqual(hash(a), hash(same))

    def test_yaml_multiline_flow_no_layout_via_binding(self):
        # YAML flow is insignificant: a multi-line flow collection adds no layout.
        lexer = yaml_lexer()
        laid = lexer.layout(lexer.tokenize("[\n  1,\n  2\n]\n", eof=True))
        kinds = {t.kind for t in laid}
        self.assertNotIn(scilex.INDENT, kinds)
        self.assertNotIn(scilex.DEDENT, kinds)

    def test_python_continuation_no_layout_via_binding(self):
        # An insignificant bracket mode: a multi-line call is line continuation.
        lexer = bracket_lexer()
        laid = lexer.layout(lexer.tokenize("foo(\n  x,\n  y\n)\n", eof=True))
        kinds = {t.kind for t in laid}
        self.assertNotIn(scilex.INDENT, kinds)
        self.assertNotIn(scilex.DEDENT, kinds)

    def test_module_layout_default_is_positional(self):
        # Without a policy, layout() is the positional pass — a multi-line bracket
        # then DOES produce structure (invariant 1: no policy = today's layout).
        lexer = bracket_lexer()
        laid = scilex.layout(lexer.tokenize("foo(\n  x\n)\n", eof=True))
        self.assertIn(scilex.INDENT, {t.kind for t in laid})

    def test_unknown_insignificant_mode_rejected(self):
        with self.assertRaises(ValueError):
            scilex.Lexer([(0, r"a", False)], insignificant_modes=["nope"])


    def test_a_nul_in_a_pattern_is_a_byte_of_it(self):  # S-11: as in C++, where the binding refused it
        lexer = scilex.Lexer([(0, "a\x00b"), (1, "\x00")])
        self.assertEqual([(t.kind, t.lexeme) for t in lexer.tokenize("a\x00b\x00")], [(0, "a\x00b"), (1, "\x00")])
        self.assertEqual(lexer.rules[0][1], "a\x00b")

    def test_a_nul_in_an_action_target_is_part_of_the_mode_name(self):
        rules = [
            (0, r"\s+", True, ["default", "in\x00a", "in\x00b"]),
            (1, r"\(", False, [], ("push", "in\x00a")),
            (2, r"[a-z]+", False, ["in\x00a"], ("set", "in\x00b")),
            (3, r"\)", False, ["in\x00b"], ("pop",)),
        ]
        lexer = scilex.Lexer(rules, insignificant_modes=["in\x00a", "in\x00b"])
        tokens = lexer.tokenize("(\n  ab\n)", eof=True)
        self.assertEqual([(t.kind, t.mode) for t in tokens[:-1]],
                         [(1, "default"), (2, "in\x00a"), (3, "in\x00b")])
        laid = lexer.layout(tokens)
        self.assertNotIn(scilex.INDENT, [t.kind for t in laid])

    def test_a_nul_in_a_mode_name_is_escaped_in_error_messages(self):
        rules = [
            (0, "a", False, [], ("push", "m\x00a")),
            (1, "b", False, ["m\x00a"], ("pop",)),
        ]
        lexer = scilex.Lexer(rules)
        with self.assertRaises(scilex.LexError) as caught:
            lexer.tokenize("a")
        self.assertIn(r"unterminated mode 'm\x00a' (entered at 1:1)", str(caught.exception))
        with self.assertRaises(scilex.LexError) as caught:
            lexer.tokenize("ax")
        self.assertIn(r"no rule matches in mode 'm\x00a' (entered at 1:1)", str(caught.exception))
        with self.assertRaises(ValueError) as caught:
            scilex.Lexer([(0, "a", False, [], ("push", "m\x00a"))])
        self.assertIn(r"empty mode 'm\x00a' (no rule is active in it)", str(caught.exception))

    def test_a_bare_str_of_modes_is_refused(self):  # S-09: it would read as its letters
        rules = [(0, "a"), (1, "b", False, ["flow"])]
        refused = {
            "Lexer insignificant_modes": lambda: scilex.Lexer(rules, insignificant_modes="flow"),
            "Lexer dfa_modes": lambda: scilex.Lexer(rules, dfa_modes="default"),
            "Layout": lambda: scilex.Layout("flow"),
            "layout": lambda: scilex.layout([], "flow"),
            "Grammar": lambda: scilex.Grammar(rules, ["A", "B"], "flow"),
        }
        for name, call in refused.items():
            with self.subTest(name):
                with self.assertRaises(TypeError) as caught:
                    call()
                self.assertIn("not a bare str (write ['", str(caught.exception))
        self.assertEqual(scilex.Lexer(rules, insignificant_modes=["flow"]).insignificant_modes, ["flow"])


class BindingErrorMessageTests(unittest.TestCase):
    """Direct _scilex checks: the Python wrapper normalizes these, so they exercise the C
    binding's own validation (a hand-written parser may call _scilex.compile directly)."""

    def setUp(self):
        from scilex import _scilex
        self._scilex = _scilex

    def test_pop_with_extra_argument_rejected(self):  # parse_action
        with self.assertRaises(self._scilex.error) as caught:
            self._scilex.compile([(0, "a", False, [], ("pop", "extra"))])
        self.assertIn("'pop' action takes no extra argument", str(caught.exception))

    def test_action_with_nul_in_target_or_operation(self):  # parse_action reads s#, not s
        handle = self._scilex.compile([(0, "a", False, [], ("push", "m\x00a")),
                                       (1, "b", False, ["m\x00a"], ("pop",))])
        self.assertEqual([t.mode for t in self._scilex.tokenize(handle, "ab", False)], ["default", "m\x00a"])
        with self.assertRaises(self._scilex.error) as caught:
            self._scilex.compile([(0, "a", False, [], ("push\x00", "m"))])
        self.assertIn("unknown action", str(caught.exception))

    def test_in_mode_error_names_the_field(self):  # parse_in_mode param name
        with self.assertRaises(self._scilex.error) as caught:
            self._scilex.compile([(0, "a", False, "default")])  # in_mode as a bare str
        self.assertIn("in_mode must be a sequence", str(caught.exception))

    def test_dfa_modes_error_names_the_field(self):
        with self.assertRaises(self._scilex.error) as caught:
            self._scilex.compile([(0, "a", False)], "default")  # dfa_modes as a bare str
        self.assertIn("dfa_modes must be a sequence", str(caught.exception))

    def test_a_kind_past_an_int_names_itself(self):  # parse_kinds, past an int and past a C long alike
        for kind in (2**40, 2**70, -2**70):
            with self.subTest(kind=kind):
                with self.assertRaises(OverflowError) as caught:
                    self._scilex.compile([(0, "a", False, [], None, [kind])])
                self.assertEqual(str(caught.exception), f"after: kind {kind} does not fit an int")

    def test_line_start_must_be_a_bool(self):  # parse_line_start
        with self.assertRaises(self._scilex.error) as caught:
            self._scilex.compile([(0, "a", False, [], None, None, None, None, None, None, 1)])
        self.assertIn("line_start must be None, True or False", str(caught.exception))


class LineStartTests(unittest.TestCase):
    """The eleventh field keeps a rule to the start of a line (True) or to past it (False)."""

    RULES = [(0, r"[ \t]+", True), (1, r"\n"), (2, r"#[^\n]*", False, [], None, None, None, None, None, None, True),
             (3, r"#[a-z]+", False, [], None, None, None, None, None, None, False), (4, r"[a-z]+")]

    def test_a_rule_is_kept_to_its_place_on_the_line(self):
        lexer = scilex.Lexer(self.RULES)
        tokens = lexer.tokenize("# a #b\nx #c\n  #d")
        self.assertEqual([(t.kind, t.lexeme) for t in tokens],
                         [(2, "# a #b"), (1, "\n"), (4, "x"), (3, "#c"), (1, "\n"), (3, "#d")])
        self.assertEqual(lexer.pike_rules("default"), [])

    def test_the_rules_keep_the_field(self):
        lexer = scilex.Lexer(self.RULES)
        self.assertEqual(lexer.rules[2][10], True)
        self.assertEqual(lexer.rules[3][10], False)
        self.assertEqual(len(lexer.rules[4]), 3)
        self.assertEqual(scilex.Lexer(lexer.rules).rules, lexer.rules)

    def test_a_grammar_gives_the_field(self):
        grammar = scilex.parse_grammar("HEAD\t#.*\tline_start\nTAG\t#[a-z]+\tnot_line_start extend=lines\n"
                                       "WORD\t[a-z]+\textend=lines\nWS\t\\s+\tskip\n")
        self.assertEqual(grammar.rules[0][10], True)
        self.assertEqual(grammar.rules[1][8:], ("lines", None, False))
        self.assertEqual(len(grammar.rules[2]), 10)
        self.assertEqual([t.kind for t in grammar.lexer().tokenize("# x\n#y")], [0, 0])

    def test_a_line_start_that_is_not_a_bool_is_refused(self):
        with self.assertRaisesRegex(TypeError, "line_start must be None, True or False, got int"):
            scilex.Lexer([(1, "a", False, [], None, None, None, None, None, None, 1)])


class ErrorRecoveryTests(unittest.TestCase):
    """errors="token": a run of unlexable bytes becomes one ERROR token, not an exception."""

    @staticmethod
    def _word_lexer(errors="raise"):
        return scilex.Lexer([(1, "[a-z]+"), (2, r"\s+", True)], errors=errors)

    def test_default_is_raise_unchanged(self):
        with self.assertRaises(scilex.error):
            self._word_lexer().tokenize("ab @# cd")

    def test_token_policy_emits_one_error_token_per_run(self):
        toks = self._word_lexer("token").tokenize("ab @# cd")
        self.assertEqual([t.kind for t in toks], [1, scilex.ERROR, 1])
        self.assertEqual(toks[1].lexeme, "@#")
        self.assertEqual(toks[1].position.offset, 3)

    def test_error_lexeme_is_exact_bytes(self):
        toks = self._word_lexer("token").tokenize("ab\x01\x02cd")
        self.assertEqual(toks[1].kind, scilex.ERROR)
        self.assertEqual(toks[1].lexeme, "\x01\x02")

    def test_eof_inside_a_pushed_mode_yields_zero_width_error(self):
        rules = [
            (1, "[a-z]+"),
            (2, r"\s+", True),
            (3, '"', False, (), ("push", "str")),
            (4, "[a-z]+", False, ("str",)),
            (5, '"', False, ("str",), ("pop",)),
        ]
        toks = scilex.Lexer(rules, errors="token").tokenize('"ab')
        self.assertEqual(toks[-1].kind, scilex.ERROR)
        self.assertEqual(toks[-1].lexeme, "")

    def test_a_pop_at_the_root_is_an_error_token(self):
        rules = [(1, "a"), (3, r"\)", False, None, ("pop",))]
        toks = scilex.Lexer(rules, errors="token").tokenize("a)a")
        self.assertEqual([(t.kind == scilex.ERROR, t.lexeme) for t in toks],
                         [(False, "a"), (True, ")"), (False, "a")])
        self.assertEqual(toks[1].position.column, 2)
        with self.assertRaises(scilex.LexError):  # raise: unchanged
            scilex.Lexer(rules).tokenize("a)a")

    def test_invalid_errors_value_rejected(self):
        with self.assertRaises(ValueError):
            scilex.Lexer([(1, "a")], errors="skip")


class ColumnUnitTests(unittest.TestCase):
    """columns="bytes"|"codepoints"|"utf16": the token stream is identical; only column changes."""

    @staticmethod
    def _lexer(columns):
        return scilex.Lexer([(1, "[a-z]+"), (2, r"\s+", True), (3, ".")], columns=columns)

    def test_default_is_bytes(self):
        self.assertEqual(scilex.Lexer([(1, "[a-z]+")]).column_unit, "bytes")

    def test_the_three_units_diverge_after_an_astral_codepoint(self):
        text = "ab\U0001F600cd"  # ab<emoji>cd
        self.assertEqual(self._lexer("bytes").tokenize(text)[-1].position.column, 7)       # 2 + 4 bytes
        self.assertEqual(self._lexer("codepoints").tokenize(text)[-1].position.column, 4)  # 3 codepoints
        self.assertEqual(self._lexer("utf16").tokenize(text)[-1].position.column, 5)       # emoji = 2

    def test_column_unit_is_introspectable(self):
        for unit in ("bytes", "codepoints", "utf16"):
            self.assertEqual(self._lexer(unit).column_unit, unit)

    def test_invalid_columns_value_rejected(self):
        with self.assertRaises(ValueError):
            scilex.Lexer([(1, "a")], columns="graphemes")


class UnicodeIdentifierTests(unittest.TestCase):
    r"""\w+ reads Unicode identifiers (café); (?a)\w+ stays ASCII and keeps the DFA."""

    IDENT = 1
    WS = 2

    def _lexer(self, word_pattern, dfa_modes=()):
        return scilex.Lexer([(self.IDENT, word_pattern), (self.WS, r"(?a)\s+", True)],
                            dfa_modes=dfa_modes)

    def test_text_word_reads_a_unicode_identifier(self):
        toks = self._lexer(r"\w+").tokenize("café 変数")
        self.assertEqual(toks[0].kind, self.IDENT)
        self.assertEqual(toks[0].lexeme, "café")   # decoded back to str
        self.assertEqual(toks[-1].lexeme, "変数")

    def test_ascii_pinned_word_does_not_span_non_ascii(self):
        with self.assertRaises(scilex.error):
            self._lexer(r"(?a)\w+").tokenize("café")  # stops at 'caf', é is unlexable

    def test_unicode_shorthand_leaves_the_dfa(self):
        pinned = self._lexer(r"(?a)\w+", ("default",))
        unicode = self._lexer(r"\w+", ("default",))
        self.assertEqual(pinned.pike_rules(), [])
        self.assertIn(0, unicode.pike_rules())  # the word rule stays on the regular engine
        with self.assertRaises(scilex.error):
            unicode.pike_rules("nowhere")



class ErrorTaxonomyTests(unittest.TestCase):
    """LexError for input no rule can lex, LayoutError for indentation layout refuses, both subclasses
    of scilex.error; a bad pattern stays a plain scilex.error."""

    def test_lexing_failures_raise_lex_error_on_every_path(self):
        lx = scilex.Lexer([(0, r"[a-z]+")])
        for label, call in (("tokenize", lambda: lx.tokenize("ab!")),
                            ("scan, a later step", lambda: list(lx.scan("ab!"))),
                            ("scan, the first step", lambda: list(lx.scan("!")))):
            with self.subTest(label):
                with self.assertRaises(scilex.LexError) as caught:
                    call()
                self.assertIsInstance(caught.exception, scilex.error)
                self.assertIsNotNone(caught.exception.position)

    def test_layout_failures_raise_layout_error(self):
        lx = scilex.Lexer([(0, r"[ \n]+", True), (1, r"[a-z]+")])
        with self.assertRaises(scilex.LayoutError) as caught:
            lx.layout(lx.tokenize("a\n    b\n  c\n", eof=True))
        self.assertEqual(caught.exception.position.line, 3)
        self.assertNotIsInstance(caught.exception, scilex.LexError)

    def test_a_bad_pattern_is_neither(self):
        with self.assertRaises(scilex.error) as caught:
            scilex.Lexer([(0, "(")])
        self.assertNotIsInstance(caught.exception, (scilex.LexError, scilex.LayoutError))

if __name__ == "__main__":
    unittest.main()


class EndOfTests(unittest.TestCase):
    """Lexer.end_of: where a token ends, in the lexer's column unit."""

    SOURCE = "ab\N{GRINNING FACE}\N{LATIN SMALL LETTER E WITH ACUTE}\n  cd"

    def lexer(self, columns):
        # No skip rule: every byte is some token, so each end is the next start.
        return scilex.Lexer([(1, r"[a-z]+"), (2, r"\s+"), (3, r".")], columns=columns)

    def test_each_end_is_the_next_start_in_every_unit(self):
        for columns in ("bytes", "codepoints", "utf16"):
            lexer = self.lexer(columns)
            tokens = lexer.tokenize(self.SOURCE, eof=True)
            for tok, nxt in zip(tokens, tokens[1:]):
                self.assertEqual(lexer.end_of(self.SOURCE, tok), nxt.position, (columns, tok))

    def test_bytes_source(self):
        lexer = self.lexer("codepoints")
        data = self.SOURCE.encode()
        tokens = lexer.tokenize(data, eof=True)
        self.assertEqual(lexer.end_of(data, tokens[-2]), tokens[-1].position)

    def test_a_token_from_another_source_is_refused(self):
        lexer = self.lexer("bytes")
        token = lexer.tokenize("ab cd")[2]
        with self.assertRaises(ValueError):
            lexer.end_of("ab xy", token)
        with self.assertRaises(ValueError):
            lexer.end_of("ab", token)


class ErrorCauseTests(unittest.TestCase):
    """A positioned error keeps its cause: each failure reads as itself, not as "no rule matches"."""

    def cause(self, rules, text):
        with self.assertRaises(scilex.LexError) as caught:
            scilex.Lexer(rules).tokenize(text)
        return str(caught.exception)

    def test_no_rule_matches(self):
        message = self.cause([(1, r"[a-z]+")], "ab@")
        self.assertIn("no rule matches", message)
        self.assertIn("line 1, column 3", message)

    def test_a_pop_at_the_root(self):
        message = self.cause([(2, r"[a-z]+"), (1, r"\)", False, [], ("pop",))], "a)")
        self.assertIn("cannot pop the mode stack", message)
        self.assertIn("line 1, column 2", message)
        self.assertNotIn("no rule matches", message)

    def test_a_zero_length_match(self):
        message = self.cause([(1, r"a*")], "b")
        self.assertIn("zero-length match", message)
        self.assertNotIn("no rule matches", message)

    def test_an_unterminated_mode(self):
        message = self.cause([(1, r"\(", False, [], ("push", "in")), (2, r"[a-z]+", False, ["in"])], "(ab")
        self.assertIn("unterminated mode 'in'", message)
        self.assertNotIn("no rule matches", message)

    def test_the_scan_path_keeps_the_cause_too(self):
        with self.assertRaises(scilex.LexError) as caught:
            list(scilex.Lexer([(2, r"[a-z]+"), (1, r"\)", False, [], ("pop",))]).scan("a)"))
        self.assertIn("cannot pop the mode stack", str(caught.exception))


class PreviousTokenTests(unittest.TestCase):
    """A rule active only after, or except after, a token of given kinds: a `/` divides after an operand and
    opens a regex literal elsewhere."""

    OPERANDS = [1, 2, 4]
    RULES = [(0, r"\s+", True), (1, r"(?a)[a-z]+"), (2, r"[0-9]+"), (3, r"[=+(]"), (4, r"\)"),
             (5, "/", False, [], None, OPERANDS), (6, r"/[^/\n]+/[a-z]*", False, [], None, None, OPERANDS)]

    def kinds(self, lexer, text):
        return [(t.kind, t.lexeme) for t in lexer.tokenize(text)]

    def test_division_after_an_operand_and_a_regex_elsewhere(self):
        lexer = scilex.Lexer(self.RULES)
        self.assertEqual(self.kinds(lexer, "a / b"), [(1, "a"), (5, "/"), (1, "b")])
        self.assertEqual(self.kinds(lexer, "x = /ab+/g"), [(1, "x"), (3, "="), (6, "/ab+/g")])
        self.assertEqual(self.kinds(lexer, "(1)/2"), [(3, "("), (2, "1"), (4, ")"), (5, "/"), (2, "2")])
        self.assertEqual(self.kinds(lexer, "/x/"), [(6, "/x/")])  # before the first token: no operand
        self.assertEqual(lexer.rules[5], (5, "/", False, [], None, self.OPERANDS, []))

    def test_a_stream_gives_the_same_tokens(self):
        lexer = scilex.Lexer(self.RULES)
        text = "x = /ab+/g + a / 2 /y/"
        stream = lexer.stream()
        streamed = [t for i in range(len(text)) for t in stream.feed(text[i])] + stream.finish()
        self.assertEqual([(t.kind, t.lexeme) for t in streamed], self.kinds(lexer, text))

    def test_the_start_is_end_of_input(self):
        lexer = scilex.Lexer([(0, r"\s+", True), (1, "#![^\n]*", False, [], None, [scilex.END_OF_INPUT]),
                              (2, "#"), (3, "[a-z]+")])
        self.assertEqual(self.kinds(lexer, "#!sh x"), [(1, "#!sh x")])
        self.assertEqual(self.kinds(lexer, "x #"), [(3, "x"), (2, "#")])

    def test_refusals(self):
        with self.assertRaises(ValueError):
            scilex.Lexer([(0, "a", False, [], None, [1], [2])])
        with self.assertRaises(TypeError):
            scilex.Lexer([(0, "a", False, [], None, ["x"])])

    def test_lex_options_name_rules(self):
        g = scilex.parse_grammar("ID\t[a-z]+\nDIV\t/\tafter=ID\nRE\t/[a-z]+/\tnot_after=ID\nWS\t\\s+\tskip\n")
        self.assertEqual(g.rules[1], (1, "/", False, [], None, [0], []))
        self.assertEqual([(g.name(t.kind), t.lexeme) for t in g.lexer().tokenize("/re/ a / b")],
                         [("RE", "/re/"), ("ID", "a"), ("DIV", "/"), ("ID", "b")])
        with self.assertRaises(scilex.GrammarError) as caught:
            scilex.parse_grammar("A\ta\nB\tb\tafter=Z\n")
        self.assertEqual((caught.exception.line, caught.exception.column), (2, 5))


class GrammarTests(unittest.TestCase):
    """The .lex format through the one C++ parser (scilex/grammar.hpp)."""

    TEXT = 'WS\t\\s+\tskip\nSTR\t"\tpush=str\nTXT\t[^"]+\tin=str\nEND\t"\tin=str pop\nID\t[a-z]+\n'

    def test_rules_and_names(self):
        g = scilex.parse_grammar(self.TEXT)
        self.assertEqual(g.names, ["WS", "STR", "TXT", "END", "ID"])
        self.assertEqual(g.rules[0], (0, r"\s+", True, [], None))
        self.assertEqual(g.rules[1], (1, '"', False, [], ("push", "str")))
        self.assertEqual(g.rules[3], (3, '"', False, ["str"], ("pop",)))
        self.assertEqual(g.name(4), "ID")
        self.assertEqual(g.name(scilex.ERROR), "?")

    def test_a_parsed_grammar_lexes(self):
        g = scilex.parse_grammar(self.TEXT)
        tokens = g.lexer().tokenize('ab "hi there" cd')
        self.assertEqual([(g.name(t.kind), t.lexeme) for t in tokens],
                         [("ID", "ab"), ("STR", '"'), ("TXT", "hi there"), ("END", '"'), ("ID", "cd")])

    def test_insignificant_directive_reaches_the_lexer(self):
        g = scilex.parse_grammar(self.TEXT.replace("WS", "%insignificant str\nWS", 1))
        self.assertEqual(g.insignificant_modes, ["str"])
        self.assertEqual(g.names, ["WS", "STR", "TXT", "END", "ID"])  # the directive is not a rule
        self.assertEqual(g.lexer().insignificant_modes, ["str"])
        self.assertEqual(g.lexer(insignificant_modes=()).insignificant_modes, [])  # an explicit choice wins
        self.assertEqual(scilex.parse_grammar(self.TEXT).insignificant_modes, [])
        with self.assertRaises(scilex.GrammarError) as caught:
            scilex.parse_grammar("A\ta\n%insignificant nope\n")
        self.assertEqual((caught.exception.line, caught.exception.column), (2, 16))

    def test_lexer_options_pass_through(self):
        lexer = scilex.parse_grammar("A\t[a-z]+\n").lexer(errors="token", columns="codepoints")
        self.assertEqual(lexer.column_unit, "codepoints")
        self.assertEqual([t.kind for t in lexer.tokenize("ab!")], [0, scilex.ERROR])

    def test_errors_carry_line_column_and_cause(self):
        with self.assertRaises(scilex.GrammarError) as caught:
            scilex.parse_grammar("ID\t[a-z]+\nBAD\ta(\n", "g.lex")
        error = caught.exception
        self.assertIsInstance(error, scilex.error)
        self.assertEqual((error.line, error.column), (2, 6))
        self.assertTrue(error.cause.startswith("invalid regex: "))
        self.assertTrue(str(error).startswith("g.lex:2:6: invalid regex: "))
        with self.assertRaises(scilex.GrammarError) as caught:
            scilex.parse_grammar("A\ta\tbogus\n")
        self.assertEqual(caught.exception.cause,
                         "unknown option 'bogus' (expected skip, in=, push=, set=, pop, after=, not_after=, "
                         "line_start, not_line_start, indent=, extend=, continue= or fragment)")
        with self.assertRaises(scilex.GrammarError) as caught:
            scilex.parse_grammar("# nothing\n")
        self.assertEqual(caught.exception.line, 0)
        with self.assertRaises(scilex.GrammarError) as caught:
            scilex.parse_grammar("A\ta\nS\t\"\tpush=strr\nT\t[^\"]+\tin=str\n")
        self.assertEqual((caught.exception.line, caught.exception.column), (2, 5))
        self.assertEqual(caught.exception.cause, "no rule is active in mode 'strr' (give one in=strr)")

    def test_a_byte_order_mark_is_not_part_of_a_name(self):
        self.assertEqual(scilex.parse_grammar("\ufeffWS\t\\s+\tskip\nID\t[a-z]+\n").names, ["WS", "ID"])

    def test_load_grammar_names_its_file(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "bad.lex")
            with open(path, "w", encoding="utf-8") as handle:
                handle.write("A\ta(\n")
            with self.assertRaises(scilex.GrammarError) as caught:
                scilex.load_grammar(path)
            self.assertTrue(str(caught.exception).startswith(path + ":1:"))
            good = os.path.join(tmp, "good.lex")
            with open(good, "w", encoding="utf-8") as handle:
                handle.write("N\t[0-9]+\n")
            self.assertEqual(scilex.load_grammar(good).names, ["N"])
