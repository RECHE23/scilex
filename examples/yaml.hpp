/*!
 * \file yaml.hpp
 * \brief A YAML-ish lexer — modes (block/flow) meeting the layout pass.
 *
 * The third modal profile, distinct from Python (deep nesting + rule sharing) and
 * XML (many shallow modes): YAML combines significant block indentation with flow
 * collections. `block` is the root mode; `flow` is the single pushed mode, entered
 * by `{` or `[` (from block OR a flow, so flow collections nest) and left by `}` /
 * `]`. Block indentation is recovered by the layout pass from token positions.
 *
 * Modes & Layout: the decoupling, and Level A
 *   layout() is positional; by default it is mode-blind. Layout Awareness Level A
 *   makes it opt-in mode-aware (each token carries its mode; a per-mode policy
 *   marks a mode significant|insignificant), and THIS grammar uses it: `flow` is
 *   insignificant, so a multi-line flow collection adds no INDENT/DEDENT — without
 *   touching the scan. Two invariants hold: (1) no policy ⇒ byte-for-byte the
 *   positional pass, zero-cost; (2) the MODE is the single source of truth for the
 *   policy — no per-rule flag. See include/scilex/layout.hpp.
 *
 * Level B: block scalars and continued plain scalars
 *   A block scalar's body (`|`, `>`) and a plain scalar continued on the next line
 *   end where the indentation of the node they belong to says. The rules give the
 *   lexer YAML's indentation roles (scilex::rule_indentation): `-` and `?` open a
 *   block at their column, a scalar, quoted string, anchor, alias, tag or flow opener
 *   is a key candidate, `:` opens a block at the key's column, `---` and `...` close
 *   them all — the stack of PyYAML's scanner. The block header extends over its
 *   body, the block-mode plain scalar over the lines indented past its block, each
 *   read by YAML's continuation pattern. `flow` takes no part (insignificant).
 *
 * What this grammar covers (`make yaml-oracle` holds it to PyYAML's scanner)
 *   - mappings `key: value`, block sequences `- item`, explicit keys `? k`;
 *   - flow collections `{…}` / `[…]`, single- or multi-line (nesting via the
 *     stack; multi-line adds no spurious layout, via Level A);
 *   - plain scalars as YAML 1.2 reads them on a line: several words, a `:` or a
 *     `#` glued inside (`http://x.y/z`, `12:30`, `a#b`), number/bool/null typing
 *     left to the parser;
 *   - comments `#…`, anchors `&a` / aliases `*a`, tags (`!t`, `!!str`, `!e!t`,
 *     `!<tag:…>`), documents `---` / `...`, directives `%YAML 1.2`;
 *   - strings `"…"` (with `\`-escapes) and `'…'` (with `''` escapes);
 *   - block scalars `|` / `>` (with chomping and indentation indicators) as one
 *     token, header to body, and plain scalars continued on the next lines;
 *   - block indentation via layout(), with the lexer's entry and value roles: the compact `- key:` nests at its
 *     key, and a value on the line below its key opens no block, as PyYAML's indentation stack takes them.
 *
 * REAL notes (reusable): REAL supports lookahead `(?=…)`, as the Fortran grammar uses,
 * but its DFA does not, so `-(?=\s|$)` would run on the general engine instead of the
 * mode's DFA. Instead `-` is a 1-char rule listed before the scalar, and the plain
 * scalar may start with `-`: `-5` wins as a scalar by maximal munch while a bare `-`
 * (sequence marker) stays a dash — the documented approximation. Likewise `:` is one
 * token; telling a mapping `:` from a `:` in a scalar (a URL, a time) is left to the
 * parser (out of this sample).
 */
#ifndef SCILEX_EXAMPLE_YAML_HPP
#define SCILEX_EXAMPLE_YAML_HPP

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <scilex/scilex.hpp>
#include <scilex/layout.hpp>

namespace scilex::examples::yaml {

  //! \brief YAML-ish token kinds. Whitespace and comments are skip rules.
  enum kind
  {
    ws,
    comment,
    anchor,     //!< `&name`
    alias,      //!< `*name`
    tag,        //!< `!name`
    dq,         //!< double-quoted string
    sq,         //!< single-quoted string (with `''` escapes)
    scalar,     //!< a plain scalar (block or flow context)
    colon,      //!< `:`
    dash,       //!< `-` (a block sequence marker)
    comma,      //!< `,` (a flow separator; read in a block too, as YAML's scanner reads it)
    flow_open,  //!< `{` / `[` — pushes `flow`
    flow_close, //!< `}` / `]` — pops `flow`
    question,   //!< `?` (an explicit key)
    document,   //!< `---` / `...` (a document's start or end)
    directive,  //!< `%YAML 1.2`, `%TAG …` (the rest of the line)
    block,      //!< a block scalar, `|`, `>-`, `|2`, its body included
  };

  //! \brief A printable name for each kind, including the layout / EOF tokens.
  inline const char* kind_name(int k)
  {
    switch (k) {
      case anchor:     return "ANCHOR";
      case alias:      return "ALIAS";
      case tag:        return "TAG";
      case dq:         return "DQSTRING";
      case sq:         return "SQSTRING";
      case scalar:     return "SCALAR";
      case colon:      return ":";
      case dash:       return "-";
      case comma:      return ",";
      case flow_open:  return "FLOW_OPEN";
      case flow_close: return "FLOW_CLOSE";
      case question:   return "?";
      case document:   return "DOCUMENT";
      case directive:  return "DIRECTIVE";
      case block:      return "BLOCK";
      case scilex::newline:      return "NEWLINE";
      case scilex::indent:       return "INDENT";
      case scilex::dedent:       return "DEDENT";
      case scilex::end_of_input: return "EOF";
      default:                   return "?";
    }
  }

  //! \brief A push/pop action targeting \p target (target ignored for pop).
  inline scilex::mode_action go(scilex::mode_action::op operation,
                                const char*             target = "")
  {
    return {.operation = operation, .target = target};
  }

  //! \brief A rule active in \p modes, optionally skipped / with an action.
  inline scilex::rule rule(int                                kind,
                           const std::string&                 pattern,
                           std::vector<std::string>           modes,
                           bool                               skip   = false,
                           std::optional<scilex::mode_action> action = std::nullopt,
                           real::flags                        fl     = real::flags::none)
  {
    scilex::rule r {.kind = kind, .pattern = real::regex(pattern, fl), .skip = skip};
    r.in_mode = std::move(modes);
    r.action  = action;
    return r;
  }

  //! \brief \p r with its part in the indentation and its extension (Level B).
  inline scilex::rule indented(scilex::rule        r,
                               scilex::indent_role role,
                               scilex::extension   extend = scilex::extension::none)
  {
    r.indent = role;
    r.extend = extend;
    return r;
  }

  //! \brief Builds the YAML lexer (block is the root mode; flow is pushed).
  inline std::vector<scilex::rule> make_rules()
  {
    using op_t = scilex::mode_action::op;
    const std::vector<std::string> root {};                  // block = the default (root) mode
    const std::vector<std::string> both {"default", "flow"}; // active in block AND flow
    const std::vector<std::string> flow {"flow"};

    // A plain scalar as YAML 1.2 reads one on a line: it starts with no indicator (a `-`, `?` or `:` only when
    // something other than a blank follows), and goes on over a `:` or a `#` glued to its neighbours and over
    // blanks followed by more of it; `: ` and ` #` end it, as do a flow's `,` `[` `]` `{` `}` inside a flow. Each
    // element starts differently, so the first match is the longest and both modes stay on their DFAs.
    // A reserved `@` or a backquote may start one too: YAML refuses them there. At the start of a line a run of `-`
    // starts one before a character neither blank nor `-`, or when it is four or more long, so that `---` followed by
    // a blank is a document marker and not the start of a longer scalar (`--- |` is a marker, then a block scalar);
    // `--x` and `----` stay scalars, as `--` followed by a blank does (`dashes`), as in PyYAML. At the start of a line,
    // `-: y` stays an entry (PyYAML: the key `-`) and `---: y` a document marker (PyYAML: the key `---`, since no blank
    // follows `---`); indented or after `- `, `-: y` is one scalar (PyYAML: the key `-`). Telling any of these apart
    // takes a lookahead assertion, off the DFA. Spelled out branch by
    // branch (`-[^\s-]|--[^\s-]|---[^\s]`), the same set took the general engine 16 times as long.
    const std::string block_more   {R"re(([^\s:]|:[^\s]|[ \t]+([^\s:#]|:[^\s]))*)re"};
    const std::string block_first  {R"re([^\s\-?:,\[\]{}#&*!|>'"%]|[?:][^\s]|-+([^\s:-]|:[^\s])|----)re"};
    // Past the start of a line no document marker can begin: a `-` before anything but a blank starts a scalar.
    const std::string inside_first {R"re([^\s\-?:,\[\]{}#&*!|>'"%]|[?:][^\s]|-[^\s])re"};
    // A continued line, from its first non-blank: any character but a blank, and `#` or `: ` that would end it.
    const std::string continued    {R"re(([^\s:#]|:[^\s]))re" + block_more};
    // `--` before a blank or the end of the line: its scalar goes on only past blanks, so no third `-` makes a marker.
    const std::string dashes       {R"re(--([ \t]+([^\s:#]|:[^\s]))re" + block_more + ")?"};
    const std::string flow_first   {R"re([^\s\-?:,\[\]{}#&*!|>'"%@`]|[-?:][^\s,\[\]{}])re"};
    // Inside a flow a plain scalar goes on over line breaks too (PyYAML folds `[x\n  y]` into one scalar, `x y`).
    const std::string flow_more    {R"re(([^\s:,\[\]{}]|:[^\s,\[\]{}]|\s+([^\s:#,\[\]{}]|:[^\s,\[\]{}]))*)re"};

    std::vector<scilex::rule> rules;
    // --- shared by block and flow --------------------------------------------
    // Whitespace (newlines included — layout() recovers structure from positions).
    rules.push_back(rule(ws, R"re(\s+)re", both, /*skip=*/ true, std::nullopt, real::flags::ascii));
    rules.push_back(rule(comment, R"re(#.*)re", both, /*skip=*/ true));
    // Level B roles (scilex::rule_indentation): every token that may begin a node is a key candidate.
    using role = scilex::indent_role;
    rules.push_back(indented(rule(flow_open, R"re([{[])re", both, false, go(op_t::push, "flow")), role::key)); // nests
    rules.push_back(indented(rule(dq, R"re("(\\[\s\S]|[^"\\])*")re", both), role::key));
    rules.push_back(indented(rule(sq, R"re('([^']|'')*')re", both), role::key));
    rules.push_back(indented(rule(colon, R"re(:)re", both), role::value));
    rules.push_back(indented(rule(question, R"re(\?)re", both), role::entry));
    // A `:` ends an anchor's or an alias's name (`&a: x` is the anchor `a`, a key's), as PyYAML's scanner reads it.
    rules.push_back(indented(rule(anchor, R"re(&[^\s,\[\]{}:]+)re", both, false, std::nullopt, real::flags::ascii), role::key));
    rules.push_back(indented(rule(alias, R"re(\*[^\s,\[\]{}:]+)re", both, false, std::nullopt, real::flags::ascii), role::key));
    // `!`, `!local`, `!!str`, `!e!tag` and the verbatim `!<tag:…>`.
    rules.push_back(indented(rule(tag, R"re(!<[^>\s]*>|!([A-Za-z0-9-]*!)?[A-Za-z0-9_\-/.;:%#@&=+$~()]*)re", both), role::key));
    // --- block only (the root mode) ------------------------------------------
    // Before the scalar: at the start of a line `---` and `...` are document markers, not a three-character plain
    // scalar. Past it they begin one (`a: --- x` is the scalar `--- x`, as in PyYAML).
    scilex::rule marker {indented(rule(document, R"re(---|\.\.\.)re", root), role::reset)};
    marker.at_line_start = true;
    rules.push_back(std::move(marker));
    rules.push_back(rule(directive, R"re(%[^\r\n]*)re", root));           // a CRLF line's `\r` is not the directive's
    rules.push_back(indented(rule(block, R"re([|>]([1-9][+-]?|[+-][1-9]?)?)re", root), role::none, scilex::extension::block));
    rules.push_back(indented(rule(dash, R"re(-)re", root), role::entry)); // before the scalar (see the dash note)
    // ascii \s: DFA-eligible. Continued on the lines indented past its block.
    for (const bool line_start : {true, false}) {
      const std::string pattern {"(" + (line_start ? block_first : inside_first) + ")" + block_more
                                 + (line_start ? "|" + dashes : std::string {})};
      scilex::rule plain        {indented(rule(scalar, pattern, root, false,
                                               std::nullopt, real::flags::ascii),
                                          role::key, scilex::extension::lines)};
      plain.continuation.emplace(continued, real::flags::ascii);
      plain.at_line_start = line_start;
      rules.push_back(std::move(plain));
    }
    // --- flow only -----------------------------------------------------------
    rules.push_back(rule(flow_close, R"re([}\]])re", flow, false, go(op_t::pop)));
    rules.push_back(rule(comma, R"re(,)re", both)); // in a block too, where YAML's scanner reads it as one
    rules.push_back(rule(scalar, "(" + flow_first + ")" + flow_more, flow, false, std::nullopt, real::flags::ascii));
    return rules;
  }

  //! \brief make_lexer() under the error policy and column unit given, its modes and DFA unchanged.
  //! \param[in] errors  What to do at a byte no rule can lex (see \ref scilex::lexer).
  //! \param[in] columns The unit token columns are counted in (see \ref scilex::lexer).
  //! \return The lexer.
  inline scilex::lexer make_lexer_with(scilex::error_policy errors,
                                       scilex::column_unit  columns)
  {
    // "flow" is layout-insignificant (Layout Awareness Level A): a multi-line flow
    // collection adds no INDENT/DEDENT. Block indentation stays significant.
    return scilex::lexer(make_rules(), {"flow"}, {}, errors, columns);
  }

  //! \brief Builds the lexer from its rule list (see \ref make_rules).
  inline scilex::lexer make_lexer()
  {
    return make_lexer_with(scilex::error_policy::raise, scilex::column_unit::bytes);
  }

  //! \brief A small configuration document exercising every covered context.
  inline constexpr std::string_view sample {
    R"yaml(# application config
name: SciLex
version: 2026.6
debug: false
tags: [lexer, modes, yaml]
limits: {max: 100, min: 0}
anchored: &base value
alias_ref: *base
kind: !color red
quoted: "a \"q\" b"
single: 'it''s fine'
items:
  - first
  - second
nested:
  key: deep
)yaml"};

  //! \brief True iff \p toks has exactly the kinds \p want, in order.
  inline bool kinds_are(const std::vector<scilex::token>& toks,
                        const std::vector<int>&           want)
  {
    if (toks.size() != want.size()) {
      return false;
    }
    for (std::size_t i {0}; i < want.size(); ++i) {
      if (toks[i].kind != want[i]) {
        return false;
      }
    }
    return true;
  }

  //! \brief (indents, dedents) the layout pass emits for \p src.
  inline std::pair<int, int> indent_dedent(const scilex::lexer& lex,
                                           std::string_view     src)
  {
    int indents {0};
    int dedents {0};
    for (const scilex::token& tok : scilex::layout(lex.tokenize(src, scilex::eof_policy::append),
                                                   lex.mode_significant(), lex.layout_roles())) {
      indents += static_cast<int>(tok.kind == scilex::indent);
      dedents += static_cast<int>(tok.kind == scilex::dedent);
    }
    return {indents, dedents};
  }

  //! \brief Self-check of CAPABILITIES (so `make example` gates). The limit of the
  //!        decoupled model — spurious indent in multi-line flow — is a separate
  //!        characterization test (tests/test_modes.cpp), not asserted here.
  inline bool self_check()
  {
    const scilex::lexer lex {make_lexer()};

    // (1) a mapping entry.
    if (!kinds_are(lex.tokenize("key: value"), {scalar, colon, scalar})) {
      return false;
    }
    // (2) a block sequence lexes, and its layout is balanced.
    if (!kinds_are(lex.tokenize("- a\n- b\n"), {dash, scalar, dash, scalar})) {
      return false;
    }
    if (const auto [ind, ded] = indent_dedent(lex, "- a\n- b\n"); ind != ded) {
      return false;
    }
    // (3) single-line flow collections lex, with ZERO layout structure inside.
    if (!kinds_are(lex.tokenize("[1, 2, 3]"),
                   {flow_open, scalar, comma, scalar, comma, scalar, flow_close})) {
      return false;
    }
    if (!kinds_are(lex.tokenize("{a: 1, b: 2}"),
                   {flow_open, scalar, colon, scalar, comma, scalar, colon, scalar, flow_close})) {
      return false;
    }
    if (indent_dedent(lex, "[1, 2, 3]") != std::pair<int, int> {0, 0}) {
      return false; // single line -> no indent/dedent
    }
    // A MULTI-line flow collection also adds no layout structure (Layout Awareness
    // Level A: "flow" is insignificant), where the positional pass would not.
    if (indent_dedent(lex, "[\n  1,\n  2\n]") != std::pair<int, int> {0, 0}) {
      return false;
    }
    // (4) a comment is skipped.
    if (!kinds_are(lex.tokenize("v # tail\n"), {scalar})) {
      return false;
    }
    // (5) an anchor and an alias.
    if (!kinds_are(lex.tokenize("&a x"), {anchor, scalar})
        || !kinds_are(lex.tokenize("*a"), {alias})) {
      return false;
    }
    // (6) a single-quoted string with a '' escape is one token.
    {
      const std::vector<scilex::token> toks {lex.tokenize("'it''s'")};
      if (toks.size() != 1 || toks[0].kind != sq) {
        return false;
      }
    }
    // (6b) a `:` glued inside a plain scalar is part of it, a scalar holds several words, and a document
    //      marker and a secondary tag are tokens of their own.
    if (!kinds_are(lex.tokenize("---\nurl: http://x.y/z at 12:30\nk: !!str v\n"),
                   {document, scalar, colon, scalar, scalar, colon, tag, scalar})) {
      return false;
    }
    // (6c) Level B: a block scalar is one token, its body bounded by the block of its key; a plain scalar
    //      continues on the lines indented past its block; `--- |` is a marker, then a block scalar.
    {
      const std::vector<scilex::token> toks {lex.tokenize("- run: |\n    make\n  name: a\n    b\n--- |\n x\n")};
      if (!kinds_are(toks, {dash, scalar, colon, block, scalar, colon, scalar, document, block})
          || toks[3].lexeme != "|\n    make\n" || toks[6].lexeme != "a\n    b" || toks[8].lexeme != "|\n x\n") {
        return false;
      }
    }
    // (6d) a document marker opens its line only: past the start of a line `---` or `...` begins a scalar; a flow's plain
    //      scalar goes on over a line break; a CRLF directive ends before its `\r`; a `:` ends an anchor's name.
    {
      const std::vector<scilex::token> marker  {lex.tokenize("a: --- x\nb: ...\n--- c\n")};
      const std::vector<scilex::token> flowing {lex.tokenize("[p\n  q]\n")};
      const std::vector<scilex::token> crlf    {lex.tokenize("%YAML 1.2\r\n---\r\n")};
      const std::vector<scilex::token> named   {lex.tokenize("&a: x\n*b: y\n")};
      // A run of `-` other than the marker `---` is a scalar at the start of a line, as in PyYAML (S-14).
      const std::vector<scilex::token> four    {lex.tokenize("----\n")};
      const std::vector<scilex::token> two     {lex.tokenize("-- x\n")};
      const std::vector<scilex::token> keyed   {lex.tokenize("--: y\n")};
      // Stated DFA limit (no lookahead on `---` or `-`): `---: y` starts with `document` (PyYAML reads the key `---`).
      const std::vector<scilex::token> limit   {lex.tokenize("---: y\n")};
      if (!kinds_are(named, {anchor, colon, scalar, alias, colon, scalar}) || named[0].lexeme != "&a"
          || !kinds_are(marker, {scalar, colon, scalar, scalar, colon, scalar, document, scalar}) || marker[2].lexeme != "--- x"
          || marker[5].lexeme != "..."
          || !kinds_are(flowing, {flow_open, scalar, flow_close}) || flowing[1].lexeme != "p\n  q"
          || !kinds_are(crlf, {directive, document}) || crlf[0].lexeme != "%YAML 1.2"
          || !kinds_are(four, {scalar}) || four[0].lexeme != "----" || !kinds_are(two, {scalar}) || two[0].lexeme != "-- x"
          || !kinds_are(keyed, {scalar, colon, scalar}) || keyed[0].lexeme != "--"
          || !kinds_are(limit, {document, colon, scalar}) || limit[0].lexeme != "---") {
        return false;
      }
    }
    // (7) the realistic sample lexes; its block layout is balanced with INDENTs.
    if (const auto [ind, ded] = indent_dedent(lex, sample); ind == 0 || ind != ded) {
      return false;
    }
    // (8) the compact `- key:` nests its mapping at its key, whose sibling keys continue it (one block, as PyYAML's
    //     indentation stack opens), and a value on the line below its key opens none.
    if (indent_dedent(lex, "- a:\n    b: 1\n  c: 2\n") != std::pair<int, int> {2, 2}
        || indent_dedent(lex, "k:\n  v\n") != std::pair<int, int> {0, 0}) {
      return false;
    }
    return true;
  }
} // namespace scilex::examples::yaml

#endif // SCILEX_EXAMPLE_YAML_HPP
