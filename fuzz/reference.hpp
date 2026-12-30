/*!
 * \file reference.hpp
 * \brief The fuzzing oracle: an independent reference tokenizer (the SciLex
 *        *spec*, brute-force) plus the property checks comparing it to the real
 *        lexer.
 *
 * The reference encodes SciLex's lexing **specification** directly, with **no
 * first-byte dispatch** — at each position it tries *every rule active in the
 * current mode*. The real \ref scilex::lexer reaches the same answer through the
 * per-mode first-byte dispatch (the most likely bug site). Comparing the two is
 * a non-circular equivalence oracle: any `reference != lexer` is a real bug, not
 * an artifact (the same idea as REAL's hints-disabled equivalence test, which
 * found real engine bugs).
 *
 * The reference reuses **exactly one** lexer internal: the pure free
 * \ref scilex::apply_transition. The mode-stack transition *is* the spec, so
 * sharing it verbatim (rather than cloning it) keeps the oracle non-circular on
 * rule selection while guaranteeing both sides agree on push/pop/set. The
 * reference re-derives its **own** mode name↔id map from the rules — the id
 * *numbers* never reach the token stream, only name-membership (fixed by the
 * rules) does — and keeps its own mode stack.
 *
 * The encoded spec: at each
 * position, among the rules **active in the current mode** (empty `in_mode` ⇒
 * the default mode; otherwise the listed modes), try each anchored there in the
 * whole text (a lookbehind or `^` sees what precedes the position); the
 * **longest** match wins; on an **equal length** the **earliest** rule (lowest
 * index) wins; an **empty** match (length 0) never wins; if nothing matches,
 * throw a positioned #1 error at the byte; after a match `apply_transition` may
 * push/pop/set the mode (a pop at the root is #2); a skip rule advances the
 * cursor (and still transitions) but emits no token; line/column advance over
 * the consumed bytes (a `\n` resets the column); if the input ends inside a
 * pushed mode, throw #3 at the opening position.
 */
#ifndef SCILEX_FUZZ_REFERENCE_HPP
#define SCILEX_FUZZ_REFERENCE_HPP

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <scilex/scilex.hpp>
#include <scilex/layout.hpp>

namespace scilex::fuzz {

  //! \brief The mode name↔id mapping, re-derived independently from the rules.
  //!
  //! The id *numbers* are arbitrary (they never reach the token stream); only
  //! name-membership matters, and that is fixed by the rules. So the reference
  //! interns its own ids — "default" is 0, then every `in_mode` name and every
  //! non-pop action target, in first-seen order — and stays internally
  //! consistent: \ref names is the inverse of \ref ids.
  struct mode_map
  {
    std::vector<std::string>           names; //!< id → name.
    std::map<std::string, std::size_t> ids;   //!< name → id (resolves each rule's target_id).
  };

  //! \brief Re-derives the mode map from \p rules (independent of the lexer).
  inline mode_map derive_modes(const std::vector<scilex::rule>& rules)
  {
    mode_map map;
    auto     intern = [&map](const std::string& name) {
                        if (map.ids.try_emplace(name, map.names.size()).second) {
                          map.names.push_back(name);
                        }
                      };
    intern("default"); // the root mode is always id 0
    for (const scilex::rule& candidate : rules) {
      for (const std::string& name : candidate.in_mode) {
        intern(name);
      }
      if (candidate.action && candidate.action->operation != scilex::mode_action::op::pop) {
        intern(candidate.action->target);
      }
    }
    return map;
  }

  //! \brief Is \p rule active in the mode named \p mode_name?
  //!
  //! Empty `in_mode` ⇒ the rule lives in the default mode only; otherwise it is
  //! active exactly in the modes it lists. Mirrors the lexer's per-mode rule
  //! assignment, but computed independently and by name.
  inline bool rule_active_in(const scilex::rule& rule,
                             const std::string&  mode_name)
  {
    if (rule.in_mode.empty()) {
      return mode_name == "default";
    }
    for (const std::string& name : rule.in_mode) {
      if (name == mode_name) {
        return true;
      }
    }
    return false;
  }

  //! \brief Is \p rule active after a token of kind \p previous (\ref scilex::rule::after,
  //!        \ref scilex::rule::not_after), at \p offset of \p source (\ref scilex::rule::at_line_start)? The
  //!        spec stated directly, independent of the lexer's units.
  inline bool predicate_allows(const scilex::rule& rule,
                               int                 previous,
                               std::string_view    source,
                               std::size_t         offset)
  {
    if (rule.at_line_start && *rule.at_line_start != (offset == 0 || source[offset - 1] == '\n')) {
      return false;
    }
    if (!rule.after.empty()) {
      return std::find(rule.after.begin(), rule.after.end(), previous) != rule.after.end();
    }
    return std::find(rule.not_after.begin(), rule.not_after.end(), previous) == rule.not_after.end();
  }

  //! \brief The byte length (1–4) of a valid UTF-8 codepoint at \p off, else 0 — the oracle's OWN
  //!        decoder (a table on the lead's high bits, deliberately not the lexer's branch chain), so
  //!        the two agree only if both are right on the boundary cases (overlong, surrogate, 0xF5+).
  inline std::size_t ref_utf8_len(std::string_view s,
                                  std::size_t      off)
  {
    const unsigned char lead {static_cast<unsigned char>(s[off])};
    std::size_t         len  {0};
    if (lead < 0x80U) {
      return 1;
    }
    if (lead >= 0xC2U && lead <= 0xDFU) {
      len = 2;
    }
    else if (lead >= 0xE0U && lead <= 0xEFU) {
      len = 3;
    }
    else if (lead >= 0xF0U && lead <= 0xF4U) {
      len = 4;
    }
    else {
      return 0; // 0x80–0xC1 (continuation or overlong 2-byte lead) or 0xF5–0xFF
    }
    if (off + len > s.size()) {
      return 0;
    }
    unsigned int cp {lead & (0x7FU >> len)};
    for (std::size_t k {1}; k < len; ++k) {
      const unsigned char cont {static_cast<unsigned char>(s[off + k])};
      if (cont < 0x80U || cont > 0xBFU) {
        return 0;
      }
      cp = (cp << 6U) | (cont & 0x3FU);
    }
    const bool overlong  {(len == 3 && cp < 0x800U) || (len == 4 && cp < 0x10000U)};
    const bool surrogate {cp >= 0xD800U && cp <= 0xDFFFU};
    return (overlong || surrogate || cp > 0x10FFFFU) ? 0 : len;
  }

  //! \brief The per-byte column weight of \p source under \p unit, by an independent FORWARD UTF-8
  //!        walk (the lexer decides per byte by looking *back*; this decides once, scanning *forward* —
  //!        so an off-by-one in either, e.g. an astral miscount, shows up as a disagreement).
  //!
  //! A valid codepoint's lead byte scores its unit weight (utf16: 2 for a 4-byte astral, else 1;
  //! codepoints: 1) and its continuation bytes score 0; every malformed byte scores 1. \c bytes is a
  //! flat 1. A newline is left at its weight and reset by the caller.
  inline std::vector<std::size_t> column_weights(std::string_view       source,
                                                 scilex::column_unit    unit)
  {
    std::vector<std::size_t> weight(source.size(), 1);
    if (unit == scilex::column_unit::bytes) {
      return weight; // every byte is one column
    }
    std::size_t i {0};
    while (i < source.size()) {
      const std::size_t len {ref_utf8_len(source, i)};
      if (len == 0) {
        weight[i] = 1; // a malformed byte stands alone
        ++i;
      }
      else {
        weight[i] = (unit == scilex::column_unit::utf16 && len == 4) ? 2 : 1;
        for (std::size_t j {1}; j < len; ++j) {
          weight[i + j] = 0; // continuations fold into their lead
        }
        i += len;
      }
    }
    return weight;
  }

  //! \brief The length of the token of \p r matched for \p len bytes at \p start of \p source, once Level B has
  //!        extended it, and \p indents updated (scilex::rule_indentation): the lexer's pure pieces, shared
  //!        verbatim as apply_transition is, over the whole text. \p significant: whether its mode takes part.
  inline std::size_t reference_extend(const scilex::rule&   r,
                                      std::string_view      source,
                                      scilex::position      start,
                                      std::size_t           len,
                                      scilex::indent_state& indents,
                                      bool                  significant)
  {
    if (r.skip || !scilex::takes_part(r) || !significant) {
      return len;
    }
    if (r.extend != scilex::extension::none) {
      const std::ptrdiff_t    reference {scilex::indent_reference(r, start, indents)};
      const std::size_t       end       {start.offset + len};
      scilex::extent_progress progress  {};
      len = *(r.extend == scilex::extension::block
                ? scilex::block_extent(source, end, source.substr(start.offset, len), reference, true, progress)
                : scilex::lines_extent(source, end, r.continuation ? *r.continuation : r.pattern, reference, true, progress))
            - start.offset;
    }
    scilex::apply_indent(r, start, indents);
    return len;
  }

  //! \brief The modes \p lex was built to treat as insignificant, by name.
  inline std::vector<std::string> insignificant_modes(const scilex::lexer& lex)
  {
    std::vector<std::string> names;
    for (std::size_t id {0}; id < lex.mode_significant().size(); ++id) {
      if (!lex.mode_significant()[id]) {
        names.push_back(lex.mode_name(id));
      }
    }
    return names;
  }

  //! \brief Tokenizes \p source by the SciLex spec, brute-force (no dispatch).
  //!
  //! Mode-aware: keeps its own mode stack, considers only the rules active in the
  //! current mode, and drives push/pop/set through the shared
  //! \ref scilex::apply_transition (so the oracle and the lexer cannot diverge on
  //! the transition itself — only on rule selection, which is the point).
  //!
  //! \param[in]  rules        The grammar's rule list.
  //! \param[in]  source       The text to tokenize.
  //! \param[in]  emit_skipped When true, emit skip-rule matches too (used by the
  //!             coverage check); otherwise they advance the cursor silently.
  //! \param[out] modes_out    When non-null, receives the mode name each emitted
  //!             token was lexed in (1:1 with the returned tokens) — lets the
  //!             munch re-check stay mode-correct.
  //! \return The tokens in source order.
  //! \throws scilex::lex_error (positioned) on #1 (no active rule), #2 (pop at
  //!         the root, via apply_transition), or #3 (input ends inside a mode).
  inline std::vector<scilex::token> reference_tokenize(const std::vector<scilex::rule>& rules,
                                                       std::string_view                 source,
                                                       bool                             emit_skipped  = false,
                                                       std::vector<std::string>*        modes_out     = nullptr,
                                                       scilex::column_unit              unit          = scilex::column_unit::bytes,
                                                       const std::vector<std::string>&  insignificant = {})
  {
    // A local copy with each transition's target id pre-resolved (independently, from
    // the oracle's own mode map), so the shared apply_transition reads the same field
    // the lexer does — keeping the pivot verbatim now that it no longer takes the map.
    std::vector<scilex::rule> local {rules};
    const mode_map            modes {derive_modes(local)};
    for (scilex::rule& candidate : local) {
      if (candidate.action && candidate.action->operation != scilex::mode_action::op::pop) {
        candidate.action->target_id = modes.ids.at(candidate.action->target);
      }
    }
    const std::vector<std::size_t> weight   {column_weights(source, unit)};
    std::vector<scilex::token>     out;
    scilex::position               cursor   {0, 1, 1};
    std::vector<scilex::frame>     stack    {scilex::frame {.mode_id = 0, .entry_pos = cursor}};
    int                            previous {scilex::end_of_input}; // the last emitted (unskipped) kind
    scilex::indent_state           indents  {};                     // the open blocks (Level B)
    while (cursor.offset < source.size()) {
      const std::string&     mode_name {modes.names[stack.back().mode_id]};
      std::size_t            best_len  {0};
      const scilex::rule*    best      {nullptr};
      for (const scilex::rule& candidate : local) {
        if (!rule_active_in(candidate, mode_name) || !predicate_allows(candidate, previous, source, cursor.offset)) {
          continue; // brute-force, but only over the rules active in this mode, after this token
        }
        // In the whole text, as the lexer matches: a lookbehind or `^` sees what precedes the token.
        const auto        matched {candidate.pattern.match(source, cursor.offset)};
        const std::size_t len     {matched ? static_cast<std::size_t>(matched.end()) - cursor.offset : 0};
        // Longest wins; updating only on a STRICTLY longer match keeps the
        // earliest rule on a tie (the spec's order tie-break). Empty (len 0) never wins.
        if (len > 0 && len > best_len) {
          best_len = len;
          best     = &candidate;
        }
      }
      if (best == nullptr) {
        throw scilex::lex_error("no rule matches in the current mode", cursor); // #1, at the byte
      }
      const scilex::position start {cursor};
      best_len = reference_extend(*best, source, start, best_len, indents,
                                  std::ranges::find(insignificant, mode_name) == insignificant.end());
      for (std::size_t i {0}; i < best_len; ++i) {
        if (source[cursor.offset + i] == '\n') {
          ++cursor.line;
          cursor.column = 1;
        }
        else {
          cursor.column += weight[cursor.offset + i];
        }
      }
      cursor.offset += best_len;
      if (emit_skipped || !best->skip) {
        out.push_back(scilex::token {best->kind, source.substr(start.offset, best_len), start});
        if (modes_out != nullptr) {
          modes_out->push_back(mode_name); // the mode this token was lexed in
        }
      }
      if (!best->skip) {
        previous = best->kind;
      }
      // The transition is part of the spec: share the lexer's pure pivot verbatim
      // (a pop at the root throws #2 here, at start, exactly as the lexer does).
      scilex::apply_transition(*best, start, stack);
    }
    if (stack.size() > 1) {                                                 // input ran out inside a pushed mode
      throw scilex::lex_error("unterminated mode", stack.back().entry_pos); // #3, at the opening
    }
    return out;
  }

  //! \brief Does some rule active in \p mode_name match (positive length) at \p offset in \p source?
  //!        The recovery reference's resync stop test — the smallest such offset ends an error run.
  //!        Independent of the lexer (brute-force over the rules, no dispatch).
  inline bool reference_matches_here(const std::vector<scilex::rule>& rules,
                                     const std::string&               mode_name,
                                     std::string_view                 source,
                                     std::size_t                      offset,
                                     int                              previous)
  {
    for (const scilex::rule& candidate : rules) {
      if (!rule_active_in(candidate, mode_name) || !predicate_allows(candidate, previous, source, offset)) {
        continue;
      }
      const auto matched {candidate.pattern.match(source, offset)};
      if (matched && static_cast<std::size_t>(matched.end()) > offset) {
        return true;
      }
    }
    return false;
  }

  //! \brief Tokenizes \p source by the SciLex spec **with error recovery** (\ref
  //!        scilex::error_policy::token), brute-force and independent of the lexer. Encodes the full
  //!        policy: a no-match run (#1) becomes one \ref scilex::error_token token holding the exact
  //!        offending bytes, recovered at the smallest later position where an active rule matches
  //!        (>0), staying in the current mode (no transition); a pop at the root (#2) emits the matched
  //!        bytes as one error token, a skip rule's included, and stays at the root; a zero-length win (#4)
  //!        stays fatal (thrown); input ending inside a pushed mode (#3) yields one zero-width error token
  //!        at the EOF, then unwinds to the root. Never throws on #1/#2/#3.
  //!
  //! \param[out] modes_out When non-null, receives the mode name each emitted token was lexed in.
  //! \throws scilex::lex_error on #4 (zero-length), the fatal case, or a push past scilex::max_mode_depth.
  inline std::vector<scilex::token> reference_tokenize_recover(const std::vector<scilex::rule>& rules,
                                                               std::string_view                 source,
                                                               bool                             emit_skipped  = false,
                                                               std::vector<std::string>*        modes_out     = nullptr,
                                                               scilex::column_unit              unit          = scilex::column_unit::bytes,
                                                               const std::vector<std::string>&  insignificant = {})
  {
    std::vector<scilex::rule> local {rules};
    const mode_map            modes {derive_modes(local)};
    for (scilex::rule& candidate : local) {
      if (candidate.action && candidate.action->operation != scilex::mode_action::op::pop) {
        candidate.action->target_id = modes.ids.at(candidate.action->target);
      }
    }
    const std::vector<std::size_t> weight {column_weights(source, unit)};
    std::vector<scilex::token>     out;
    scilex::position               cursor {0, 1, 1};
    std::vector<scilex::frame>     stack  {scilex::frame {.mode_id = 0, .entry_pos = cursor}};
    const auto                     emit   {[&](const scilex::token& tok, const std::string& mode_name) {
                                             out.push_back(tok);
                                             if (modes_out != nullptr) {
                                               modes_out->push_back(mode_name);
                                             }
                                           }};
    const auto                     step   {[&source, &weight](scilex::position& at) {
                                             if (source[at.offset] == '\n') {
                                               ++at.line;
                                               at.column = 1;
                                             }
                                             else {
                                               at.column += weight[at.offset];
                                             }
                                             ++at.offset;
                                           }};
    int                  previous {scilex::end_of_input}; // the last emitted kind, an error run's included
    scilex::indent_state indents  {};                     // the open blocks (Level B)
    while (cursor.offset < source.size()) {
      const std::string&     mode_name {modes.names[stack.back().mode_id]};
      std::size_t            best_len  {0};
      const scilex::rule*    best      {nullptr};
      bool                   any       {false}; // some rule matched, possibly empty
      for (const scilex::rule& candidate : local) {
        if (!rule_active_in(candidate, mode_name) || !predicate_allows(candidate, previous, source, cursor.offset)) {
          continue;
        }
        const auto matched {candidate.pattern.match(source, cursor.offset)};
        if (matched) {
          any = true;
          const std::size_t len {static_cast<std::size_t>(matched.end()) - cursor.offset};
          if (len > best_len) {
            best_len = len;
            best     = &candidate;
          }
        }
      }
      if (best_len == 0) {
        if (any) {
          throw scilex::lex_error("zero-length match in the current mode", cursor); // #4, fatal
        }
        // #1 recovery: accumulate the maximal unmatched byte run into one error token.
        const scilex::position err_start {cursor};
        step(cursor); // the byte at err_start is unmatched by definition
        while (cursor.offset < source.size()
               && !reference_matches_here(local, mode_name, source, cursor.offset, previous)) {
          step(cursor);
        }
        emit(scilex::token {scilex::error_token, source.substr(err_start.offset, cursor.offset - err_start.offset),
                            err_start, stack.back().mode_id},
             mode_name);
        previous = scilex::error_token;
        continue; // stay in the mode, no transition
      }
      const scilex::position start {cursor};
      best_len = reference_extend(*best, source, start, best_len, indents,
                                  std::ranges::find(insignificant, mode_name) == insignificant.end());
      for (std::size_t i {0}; i < best_len; ++i) {
        step(cursor);
      }
      if (best->action && best->action->operation == scilex::mode_action::op::pop && stack.size() == 1) {
        // #2 recovery: the matched bytes become one error token, a skip rule's included; no transition.
        emit(scilex::token {scilex::error_token, source.substr(start.offset, best_len), start, stack.back().mode_id},
             mode_name);
        previous = scilex::error_token;
        continue;
      }
      if (emit_skipped || !best->skip) {
        emit(scilex::token {best->kind, source.substr(start.offset, best_len), start, stack.back().mode_id},
             mode_name);
      }
      if (!best->skip) {
        previous = best->kind;
      }
      scilex::apply_transition(*best, start, stack);
    }
    if (stack.size() > 1) {
      // #3 recovery: one zero-width error at the EOF, then unwind to the root.
      emit(scilex::token {scilex::error_token, source.substr(cursor.offset, 0), cursor, stack.back().mode_id},
           modes.names[stack.back().mode_id]);
      stack.resize(1);
    }
    return out;
  }

  //! \brief Two token streams are equal iff every kind, lexeme, and position match.
  inline bool tokens_equal(const std::vector<scilex::token>& a,
                           const std::vector<scilex::token>& b)
  {
    if (a.size() != b.size()) {
      return false;
    }
    for (std::size_t i {0}; i < a.size(); ++i) {
      if (a[i].kind != b[i].kind || a[i].lexeme != b[i].lexeme
          || a[i].start.offset != b[i].start.offset || a[i].start.line != b[i].start.line
          || a[i].start.column != b[i].start.column) {
        return false;
      }
    }
    return true;
  }

  //! \brief Outcome of an oracle run: ok, or the first invariant that failed.
  struct result
  {
    bool        ok        {true};
    const char* invariant {nullptr}; //!< Which invariant failed (nullptr when ok).
  };

  //! \brief Runs every applicable property invariant for one (grammar, input).
  //!
  //! Invariants: 3 total coverage, 4 maximal munch (independent),
  //! 5 lazy == eager, 6 layout balance (when \p has_layout), 7 positioned error,
  //! 8 determinism. (1 no-crash / 2 termination are the harness's job — sanitizers
  //! and a bound.) The reference-vs-lexer equivalence is the spine of 3-4.
  //!
  //! \param[in] rules      The grammar's rule list (for the independent reference).
  //! \param[in] lex        The real lexer (same grammar) — the system under test.
  //! \param[in] input      The text to tokenize.
  //! \param[in] has_layout Whether to run the indentation-layout balance check.
  inline result check(const std::vector<scilex::rule>& rules,
                      const scilex::lexer&             lex,
                      std::string_view                 input,
                      bool                             has_layout)
  {
    // --- reference vs lexer: they must agree (the dispatch / munch gate) ---
    bool                       reference_threw {false};
    std::size_t                reference_pos   {0};
    std::vector<scilex::token> reference;
    std::vector<std::string>   reference_modes; // the mode each reference token was lexed in
    try {
      reference = reference_tokenize(rules, input, false, &reference_modes, lex.columns(), insignificant_modes(lex));
    }
    catch (const scilex::lex_error& error) {
      reference_threw = true;
      reference_pos   = error.where().offset;
    }

    bool                       lexer_threw {false};
    std::size_t                lexer_pos   {0};
    std::vector<scilex::token> eager;
    try {
      eager = lex.tokenize(input);
    }
    catch (const scilex::lex_error& error) {
      lexer_threw = true;
      lexer_pos   = error.where().offset;
    }

    if (reference_threw != lexer_threw) {
      return {false, "equivalence: reference and lexer disagree on whether the input lexes"};
    }
    if (lexer_threw) {
      if (reference_pos != lexer_pos) {
        return {false, "error position: reference and lexer disagree"};
      }
      if (lexer_pos >= input.size()) { // #7 positioned error within bounds
        return {false, "error position out of bounds"};
      }
      return {true, nullptr};              // both refuse the same in-bounds position — agreement
    }
    if (!tokens_equal(reference, eager)) { // #4 munch + the dispatch decision
      return {false, "maximal munch: reference != lexer (dispatch divergence)"};
    }

    // --- #5 lazy scan == eager tokenize (the shared scan_next, both paths) ---
    std::vector<scilex::token> lazy;
    for (const scilex::token& tok : lex.scan(input)) {
      lazy.push_back(tok);
    }
    if (!tokens_equal(lazy, eager)) {
      return {false, "lazy scan != eager tokenize"};
    }

    // --- #8 determinism ---
    if (!tokens_equal(lex.tokenize(input), eager)) {
      return {false, "tokenize is not deterministic"};
    }

    // --- #3 total coverage: every byte consumed exactly once, contiguously ---
    const std::vector<scilex::token> all     {reference_tokenize(rules, input, true, nullptr, lex.columns(), insignificant_modes(lex))};
    std::size_t                      covered {0};
    for (const scilex::token& tok : all) {
      if (tok.start.offset != covered) {
        return {false, "coverage: a gap or overlap between consumed spans"};
      }
      covered += tok.lexeme.size();
    }
    if (covered != input.size()) {
      return {false, "coverage: the input was not fully consumed"};
    }

    // --- #4 independent per-token munch re-check (mode-aware) ---
    // reference == eager (checked above), so reference_modes aligns 1:1 with eager.
    for (std::size_t i {0}; i < eager.size(); ++i) {
      const scilex::token&     tok       {eager[i]};
      const std::string&       mode_name {reference_modes[i]};
      std::size_t              longest   {0};
      bool                     kind_fits {false};
      std::vector<std::size_t> heads;                                                         // the matches of this kind's extending rules, shorter than the lexeme
      const int                previous  {i == 0 ? scilex::end_of_input : eager[i - 1].kind}; // no error runs: the policy raises
      for (const scilex::rule& candidate : rules) {
        if (!rule_active_in(candidate, mode_name) || !predicate_allows(candidate, previous, input, tok.start.offset)) {
          continue; // only the rules the lexer could have used in this mode, after the token before
        }
        const auto        matched {candidate.pattern.match(input, tok.start.offset)};
        const std::size_t len     {matched ? static_cast<std::size_t>(matched.end()) - tok.start.offset : 0};
        if (len > longest) {
          longest = len;
        }
        if (candidate.kind == tok.kind && len == tok.lexeme.size() && len > 0) {
          kind_fits = true; // (a) a rule of this kind matches this lexeme anchored
        }
        if (candidate.kind == tok.kind && candidate.extend != scilex::extension::none && len > 0
            && len < tok.lexeme.size()) {
          heads.push_back(len); // or the lexeme is a match its rule's Level B extension continued
        }
      }
      const bool extended {longest < tok.lexeme.size() && std::ranges::find(heads, longest) != heads.end()};
      if (!kind_fits && !extended) {
        return {false, "munch: the chosen kind's rule does not match the lexeme anchored"};
      }
      if (longest != tok.lexeme.size() && !extended) { // (b) no active rule matches a longer prefix here
        return {false, "munch: a rule matches a longer prefix than the chosen token"};
      }
    }

    // --- #6 layout balance (indentation languages only) ---
    if (has_layout) {
      const std::vector<scilex::token> flat {lex.tokenize(input, scilex::eof_policy::append)};
      std::vector<scilex::token>       laid;
      try {
        // Policy-aware: the lexer's significance policy, whose ids match its tokens.
        laid = scilex::layout(flat, lex.mode_significant());
      }
      catch (const scilex::layout_error&) {
        return {true, nullptr}; // inconsistent indentation → a positioned error is correct
      }
      long depth {0};
      for (const scilex::token& tok : laid) {
        if (tok.kind == scilex::indent) {
          ++depth;
        }
        else if (tok.kind == scilex::dedent) {
          --depth;
        }
        if (depth < 0) {
          return {false, "layout: a DEDENT drove the depth below zero"};
        }
      }
      if (depth != 0) {
        return {false, "layout: unbalanced INDENT/DEDENT (depth ends non-zero)"};
      }
    }
    return {true, nullptr};
  }

  //! \brief Runs the error-recovery invariants for one (grammar, input): the recovery reference must
  //!        equal the \ref scilex::error_policy::token lexer on everything — the error-run lexemes, the
  //!        positions, lazy == eager (so the DFA and Pike scan paths agree on the ERROR tokens), full
  //!        coverage, and the fatal case (#4) throwing together. A dense adversarial corpus is the
  //!        nominal input here.
  //!
  //! \param[in] rules     The grammar's rule list (for the independent recovery reference).
  //! \param[in] token_lex The lexer built with \ref scilex::error_policy::token (same grammar).
  //! \param[in] input     The text to tokenize (adversarial or benign).
  inline result check_recover(const std::vector<scilex::rule>& rules,
                              const scilex::lexer&             token_lex,
                              std::string_view                 input)
  {
    bool                       reference_threw {false};
    std::size_t                reference_pos   {0};
    std::vector<scilex::token> reference;
    try {
      reference = reference_tokenize_recover(rules, input, false, nullptr, token_lex.columns(), insignificant_modes(token_lex));
    }
    catch (const scilex::lex_error& error) {
      reference_threw = true;
      reference_pos   = error.where().offset;
    }

    bool                       lexer_threw {false};
    std::size_t                lexer_pos   {0};
    std::vector<scilex::token> eager;
    try {
      eager = token_lex.tokenize(input);
    }
    catch (const scilex::lex_error& error) {
      lexer_threw = true;
      lexer_pos   = error.where().offset;
    }

    if (reference_threw != lexer_threw) {
      return {false, "recovery: reference and token lexer disagree on whether a fatal error fires"};
    }
    if (lexer_threw) {
      if (reference_pos != lexer_pos) {
        return {false, "recovery: reference and token lexer disagree on the fatal error position"};
      }
      return {true, nullptr}; // both hit the same fatal error (#4, or a push past max_mode_depth) — agreement
    }
    if (!tokens_equal(reference, eager)) {
      return {false, "recovery: reference != token lexer (error run, kind, or position divergence)"};
    }

    // lazy scan == eager tokenize under recovery — the DFA and Pike scan paths must agree on ERRORs.
    std::vector<scilex::token> lazy;
    for (const scilex::token& tok : token_lex.scan(input)) {
      lazy.push_back(tok);
    }
    if (!tokens_equal(lazy, eager)) {
      return {false, "recovery: lazy scan != eager tokenize"};
    }
    if (!tokens_equal(token_lex.tokenize(input), eager)) {
      return {false, "recovery: token tokenize is not deterministic"};
    }

    // Total coverage: every byte consumed exactly once, contiguously (error runs and skips included).
    const std::vector<scilex::token> all     {reference_tokenize_recover(rules, input, true, nullptr, token_lex.columns(), insignificant_modes(token_lex))};
    std::size_t                      covered {0};
    for (const scilex::token& tok : all) {
      if (tok.start.offset != covered) {
        return {false, "recovery coverage: a gap or overlap between consumed spans"};
      }
      covered += tok.lexeme.size();
    }
    if (covered != input.size()) {
      return {false, "recovery coverage: the input was not fully consumed"};
    }
    return {true, nullptr};
  }

  //! \brief A token holding its own lexeme: a stream's lexemes view a buffer its next call replaces.
  struct held_token
  {
    int         kind;   //!< The kind.
    std::string lexeme; //!< A copy of the lexeme.
    std::size_t offset; //!< Its offset in the whole text.
    std::size_t line;   //!< Its line.
    std::size_t column; //!< Its column.

    //! \brief Field-wise equality.
    bool operator==(const held_token&) const = default;
  };

  //! \brief What one run over a text gives: its tokens, and where it threw.
  struct run_outcome
  {
    std::vector<held_token> tokens;                                //!< The tokens, in order.
    std::size_t             error_offset {std::string_view::npos}; //!< Where a lex_error stopped it, or npos.

    //! \brief Field-wise equality.
    bool operator==(const run_outcome&) const = default;
  };

  //! \brief Appends \p tokens to \p out, each holding its lexeme.
  inline void hold(const std::vector<scilex::token>& tokens,
                   run_outcome&                      out)
  {
    for (const scilex::token& tok : tokens) {
      out.tokens.push_back({tok.kind, std::string(tok.lexeme), tok.start.offset, tok.start.line, tok.start.column});
    }
  }

  //! \brief A stream over \p input fed in pieces that end at \p cuts (ascending offsets), then finished; on
  //!        a lex_error, the tokens the failing call decided and where it threw.
  inline run_outcome streamed(const scilex::lexer&            lex,
                              std::string_view                input,
                              const std::vector<std::size_t>& cuts)
  {
    run_outcome          out;
    scilex::token_stream stream {lex.stream()};
    try {
      std::size_t from {0};
      for (const std::size_t cut : cuts) {
        hold(stream.feed(input.substr(from, cut - from)), out);
        from = cut;
      }
      hold(stream.feed(input.substr(from)), out);
      hold(stream.finish(), out);
    }
    catch (const scilex::lex_error& error) {
      hold(error.decided(), out);
      out.error_offset = error.where().offset;
    }
    return out;
  }

  //! \brief A stream gives what \ref scilex::lexer::scan gives — the same tokens at the same positions,
  //!        and the same error with every token before it — fed byte by byte and cut in two anywhere.
  //! \param[in] lex   The lexer (any policy, column unit and DFA policy).
  //! \param[in] input The text.
  inline result check_stream(const scilex::lexer& lex,
                             std::string_view     input)
  {
    run_outcome whole;
    try {
      for (const scilex::token& tok : lex.scan(input)) {
        hold({tok}, whole);
      }
    }
    catch (const scilex::lex_error& error) {
      whole.error_offset = error.where().offset;
    }
    std::vector<std::size_t> every_byte;
    for (std::size_t cut {1}; cut < input.size(); ++cut) {
      every_byte.push_back(cut);
    }
    if (streamed(lex, input, every_byte) != whole) {
      return {false, "stream: fed byte by byte, it differs from scan"};
    }
    for (std::size_t cut {0}; cut <= input.size(); ++cut) {
      if (streamed(lex, input, {cut}) != whole) {
        return {false, "stream: cut in two, it differs from scan"};
      }
    }
    return {true, nullptr};
  }
} // namespace scilex::fuzz

#endif // SCILEX_FUZZ_REFERENCE_HPP
