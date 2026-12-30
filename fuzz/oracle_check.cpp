/*!
 * \file oracle_check.cpp
 * \brief Deterministic, seeded gate over the fuzzing oracle (\ref reference.hpp).
 *
 * Runs every property invariant for each of the nine example grammars across a
 * fixed adversarial input set — the sample, every prefix of it (truncations cut
 * tokens mid-stream), and shared hostile strings (empty, NUL/control/high bytes,
 * invalid UTF-8, unmatched delimiters, an unterminated string, long runs). This
 * is the bounded, repeatable half of the property-based oracle — wired into `make fuzz-check` /
 * `full-local-gate`; the continuous explorer is `make fuzz`. On a violation it
 * prints the grammar, the offending input, and the invariant, and exits 1.
 *
 * Then grammars drawn at random (`oracle_check [seed [grammars]]`, by default seed 1 and 400
 * grammars), each held to the reference under both error policies, in every column unit, with and
 * without its DFAs, and its stream to its scan wherever the text is cut.
 */
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "reference.hpp"

#include "cpp.hpp"
#include "css.hpp"
#include "json.hpp"
#include "fortran.hpp"
#include "julia.hpp"
#include "matlab.hpp"
#include "lisp.hpp"
#include "math.hpp"
#include "python.hpp"
#include "sql.hpp"
#include "xml.hpp"
#include "yaml.hpp"

namespace {

  //! \brief A registered grammar: its rule list, lexer, sample, and layout flag.
  struct grammar
  {
    std::string_view          name;
    std::vector<scilex::rule> (* rules)();
    scilex::lexer             (* lexer)();
    std::string_view          sample;
    bool                      has_layout;
  };

  const std::vector<grammar> grammars {
    {"json", &scilex::examples::json::make_rules, &scilex::examples::json::make_lexer,
     scilex::examples::json::sample, false},
    {"python", &scilex::examples::python::make_rules, &scilex::examples::python::make_lexer,
     scilex::examples::python::sample, true},
    {"cpp", &scilex::examples::cpp::make_rules, &scilex::examples::cpp::make_lexer,
     scilex::examples::cpp::sample, false},
    {"sql", &scilex::examples::sql::make_rules, &scilex::examples::sql::make_lexer,
     scilex::examples::sql::sample, false},
    {"css", &scilex::examples::css::make_rules, &scilex::examples::css::make_lexer,
     scilex::examples::css::sample, false},
    {"lisp", &scilex::examples::lisp::make_rules, &scilex::examples::lisp::make_lexer,
     scilex::examples::lisp::sample, false},
    {"fortran", &scilex::examples::fortran::make_rules, &scilex::examples::fortran::make_lexer,
     scilex::examples::fortran::sample, false},
    {"julia", &scilex::examples::julia::make_rules, &scilex::examples::julia::make_lexer,
     scilex::examples::julia::sample, false},
    {"matlab", &scilex::examples::matlab::make_rules, &scilex::examples::matlab::make_lexer,
     scilex::examples::matlab::sample, false},
    {"math", &scilex::examples::math::make_rules, &scilex::examples::math::make_lexer,
     scilex::examples::math::sample, false},
    {"xml", &scilex::examples::xml::make_rules, &scilex::examples::xml::make_lexer,
     scilex::examples::xml::sample, false},
    {"yaml", &scilex::examples::yaml::make_rules, &scilex::examples::yaml::make_lexer,
     scilex::examples::yaml::sample, true},
  };

  // A fixed, hostile input set shared across grammars (deterministic).
  const std::vector<std::string> adversarial {
    std::string {},                                  // empty
    std::string {'\0', '\x01', '\x02', '\x7f'},      // NUL + control bytes
    std::string {'\xff', '\xfe', '\xfd'},            // invalid UTF-8 lead bytes
    std::string {'\xc3', '\x28'},                    // invalid UTF-8 continuation
    std::string {'"', 'u', 'n', 't', 'e', 'r', 'm'}, // unterminated string-ish
    std::string {'}', '{', ']', '[', ')', '('},      // unmatched delimiters
    std::string(300, 'a'),                           // a long identifier-ish run
    std::string {' ', '\t', '\n', '\n', ' '},        // whitespace / newlines only
    std::string {'#', '!', '@', '$', '\\'},          // odd punctuation
  };

  // The nominal corpus for error recovery (error_policy::token): dense adversarial inputs no grammar
  // fully lexes, so the recover-and-resync path is the common case. Deterministic; kept modest in size
  // so the gate stays fast (recovery is exercised for correctness here, not throughput).
  std::string cycle_bytes(std::size_t n)
  {
    std::string out;
    out.reserve(n);
    for (std::size_t i {0}; i < n; ++i) {
      out.push_back(static_cast<char>((i * 37U + 17U) & 0xFFU));
    }
    return out;
  }

  std::string parasitic(std::size_t n)
  {
    static constexpr char marks[] {'@', '#', '$', '%', '^', '&', '`', '~'};
    std::string           out;
    out.reserve(n);
    for (std::size_t i {0}; i < n; ++i) {
      out.push_back(marks[i % sizeof(marks)]);
    }
    return out;
  }

  const std::vector<std::string> token_corpus {
    cycle_bytes(1024),                                      // a binary block
    std::string(1024, '\xff'),                              // a long invalid-UTF-8 run
    "\"" + std::string(1023, 'x'),                          // an unclosed quote and its body
    parasitic(1024),                                        // parasitic delimiters
    "12 @#$ 34 \xff\xff 56 }{ 78",                          // valid tokens interleaved with noise
    std::string {'\0', '\x01', 'a', 'b', '\x7f', '1', '2'}, // control bytes among real tokens
    "ab\xF0\x9F\x98\x80\ncd\xC3\xA9""ef",                   // an astral emoji + a BMP e-acute across lines
    "\xF0\x9F\x98\x80@\xC3\xA9#\xE2\x9C\x93",               // multibyte codepoints interleaved with noise
    "x\xC3\x28y\xE2\x28z\xF0\x28w",                         // truncated/broken sequences among ASCII
  };

  // Escapes non-printable bytes for a readable failure report.
  std::string preview(std::string_view input)
  {
    std::string out;
    for (std::size_t i {0}; i < input.size() && i < 60; ++i) {
      const unsigned char byte {static_cast<unsigned char>(input[i])};
      if (byte >= 0x20 && byte < 0x7f) {
        out.push_back(static_cast<char>(byte));
      }
      else {
        out += "\\x";
        const char* const hex {"0123456789abcdef"};
        out.push_back(hex[byte >> 4]);
        out.push_back(hex[byte & 0xf]);
      }
    }
    return out;
  }

  // --- multi-mode grammars ---------------------------------------------------
  // Crafted grammars that drive push/pop/set, nesting, skip-transitions and the
  // three positioned errors, checked against the lexer. The reference shares
  // apply_transition (so the transition cannot diverge); any disagreement here is
  // a real per-mode dispatch bug.
  scilex::mode_action act_push(const char* mode)
  {
    return {.operation = scilex::mode_action::op::push, .target = mode};
  }

  scilex::mode_action act_set(const char* mode)
  {
    return {.operation = scilex::mode_action::op::set, .target = mode};
  }

  scilex::mode_action act_pop()
  {
    return {.operation = scilex::mode_action::op::pop};
  }

  scilex::rule in_mode_rule(int                      kind,
                            const char             * pattern,
                            std::vector<std::string> modes,
                            bool                     skip = false)
  {
    scilex::rule rule {.kind = kind, .pattern = real::regex(pattern), .skip = skip};
    rule.in_mode = std::move(modes);
    return rule;
  }

  scilex::rule acting(scilex::rule               rule,
                      const scilex::mode_action& action)
  {
    rule.action = action;
    return rule;
  }

  // "..." string: letters-only body, so a digit inside is #1 and EOF inside is #3.
  std::vector<scilex::rule> string_grammar()
  {
    std::vector<scilex::rule> rules;
    rules.push_back({1, real::regex("[a-z]+")});
    rules.push_back({2, real::regex(R"(\s+)"), true});
    rules.push_back(acting(in_mode_rule(3, "\"", {}), act_push("str")));
    rules.push_back(in_mode_rule(4, "[a-z]+", {"str"}));
    rules.push_back(acting(in_mode_rule(5, "\"", {"str"}), act_pop()));
    return rules;
  }

  // (...) groups: the opener is active in default AND in a group, so it nests.
  std::vector<scilex::rule> nest_grammar()
  {
    std::vector<scilex::rule> rules;
    rules.push_back(acting(in_mode_rule(1, R"(\()", {"default", "grp"}), act_push("grp")));
    rules.push_back(acting(in_mode_rule(2, R"(\))", {"grp"}), act_pop()));
    rules.push_back(in_mode_rule(3, "[a-z]+", {"grp"}));
    rules.push_back({4, real::regex(R"(\s+)"), true});
    return rules;
  }

  // A pop active at the root: popping there is #2 (via the shared apply_transition).
  std::vector<scilex::rule> root_pop_grammar()
  {
    std::vector<scilex::rule> rules;
    rules.push_back({1, real::regex("[a-z]+")});
    rules.push_back(acting(in_mode_rule(2, R"(\))", {}), act_pop()));
    return rules;
  }

  // "#...\n" via set (no push): depth never grows, so EOF is clean (no #3); the \n
  // exercises the reference's line/column advance.
  std::vector<scilex::rule> set_grammar()
  {
    std::vector<scilex::rule> rules;
    rules.push_back({1, real::regex("[a-z]+")});
    rules.push_back(acting(in_mode_rule(2, "#", {}), act_set("cmt")));
    rules.push_back(in_mode_rule(3, R"([^\n]+)", {"cmt"}));
    rules.push_back(acting(in_mode_rule(4, R"(\n)", {"cmt"}), act_set("default")));
    return rules;
  }

  // <<...>> raw block: the delimiters are skipped yet still drive push/pop.
  std::vector<scilex::rule> raw_grammar()
  {
    std::vector<scilex::rule> rules;
    rules.push_back({1, real::regex("[a-z]+")});
    rules.push_back(acting(in_mode_rule(2, "<<", {}, true), act_push("raw")));
    rules.push_back(in_mode_rule(3, R"([^>]+)", {"raw"}));
    rules.push_back(acting(in_mode_rule(4, ">>", {"raw"}, true), act_pop()));
    return rules;
  }

  // A rule with no first byte that matches only at a line start (`(?m)^`): it reads before its token, so
  // the reference matches in the whole text, and an error run ends where it matches the next line's blanks.
  std::vector<scilex::rule> line_start_grammar()
  {
    std::vector<scilex::rule> rules;
    rules.push_back({.kind = 1, .pattern = real::regex(R"((?m)^[ \t]*)"), .skip = true});
    rules.push_back({.kind = 2, .pattern = real::regex("[a-d]+")});
    return rules;
  }

  //! \brief A multi-mode grammar with crafted inputs (balanced, nesting, the three errors).
  struct mode_grammar
  {
    std::string_view              name;
    std::vector<scilex::rule>     rules;
    std::vector<std::string_view> inputs;
  };

  std::vector<mode_grammar> mode_grammars()
  {
    std::vector<mode_grammar> out;
    out.push_back({"mm.string", string_grammar(),
                   {"ab cd", "\"ab\"", "x \"ab\" y", "\"\"", "\"ab", "\"a1\""}});
    out.push_back({"mm.nest", nest_grammar(),
                   {"(a(b)c)", "(a(b))", "(a", "((", ")", ""}});
    out.push_back({"mm.rootpop", root_pop_grammar(), {"ab", "a)", ")"}});
    out.push_back({"mm.set", set_grammar(), {"ab#xy\ncd", "ab#xy", "#\nab"}});
    out.push_back({"mm.raw", raw_grammar(), {"xy", "a<<bc>>d", "<<bc"}});
    out.push_back({"mm.linestart", line_start_grammar(), {"a!\n  c\n!b", "ab\n  cd", "a\n\tb", "!", "\n  a", "a!!", "a! c"}});
    return out;
  }

  // --- random grammars ----------------------------------------------------------
  // Patterns that reach every route: a lookbehind, anchors, a word boundary, Unicode classes, lazy and
  // nullable rules; and raw-byte ones (flags::bytes) that end a token inside a code point.
  constexpr std::array<const char*, 50> pattern_pool {
    "a", "b", "x", "a+", "b*", "[ab]+", "ab", "a|ab", "ab|a", "a*?b", "(?<=a)b", "(?<=ab)x", "\\bx", "x\\b",
    "a(?=b)", "a(?!b)", "^a", "a$", "(?m)^a", "(?m)b$", " +", "\\s+", "\\n", ".", "[^a]", "\\w+", "\xc3\xa9+",
    "\xf0\x9f\x98\x80", "[^\\n]*", "x[^x]*x", "(?:ab)+", "a{2}", "a{1,3}", "b?", "\\t", "[ \\t]+", "\\Ax",
    "(?<!a)b", "x(?=\\n)", "[a\xc3\xa9]+", "a\\z", "(?a)\\w+", "\\d+|x", "(?<=\\n)[ ]+", "(?i)A",
    "(?s).", "[^ab]+", "\\X", "(?<=\xc3\xa9)a", "\\p{L}+"};
  constexpr std::array<const char*, 6> byte_pattern_pool {".", "[\\x80-\\xbf]+", "\\xf0", "\\xc3", "[\\x00-\\x7f]",
                                                          "\\xff+"};
  // ASCII, line breaks, a 2-byte and a 4-byte code point, and malformed bytes.
  constexpr std::array<std::string_view, 13> text_pool {"a", "b", "x", " ", "\n", "\t", "\xc3\xa9", "\xf0\x9f\x98\x80",
                                                        "\xff", "\xc3", "\x9f", "1", "\r"};

  //! \brief A grammar drawn at random, and how to print it.
  struct drawn_grammar
  {
    std::vector<scilex::rule> rules;
    std::string               description;
  };

  //! \brief A draw in [0, n): mt19937's output is fixed by the standard, a distribution's is not.
  std::size_t draw(std::mt19937& rng,
                   std::size_t   n)
  {
    return static_cast<std::size_t>(rng()) % n;
  }

  //! \brief One to five rules, in `default`, in a second mode `m` or in both, some skipped, some with a
  //!        transition, some active only after (or except after) a drawn previous token; nothing when a
  //!        drawn pattern does not compile under its flags.
  std::optional<drawn_grammar> draw_grammar(std::mt19937& rng)
  {
    drawn_grammar     out;
    const std::size_t count {1 + draw(rng, 5)};
    for (std::size_t i {0}; i < count; ++i) {
      const bool        raw     {draw(rng, 3) == 0};
      const std::string pattern {raw ? byte_pattern_pool[draw(rng, byte_pattern_pool.size())]
                                     : pattern_pool[draw(rng, pattern_pool.size())]};
      std::optional<real::regex> compiled;
      try {
        compiled.emplace(pattern, raw ? real::flags::bytes : real::flags {});
      }
      catch (const real::regex_error&) {
        return std::nullopt;
      }
      scilex::rule rule {.kind = static_cast<int>(i), .pattern = std::move(*compiled)};
      rule.skip = draw(rng, 4) == 0;
      switch (draw(rng, 6)) {
        case 1:  rule.in_mode = {"m"}; break;
        case 2:  rule.in_mode = {"default", "m"}; break;
        default: break;
      }
      switch (draw(rng, 7)) {
        case 0:  rule.action = scilex::mode_action {.operation = scilex::mode_action::op::push, .target = "m"}; break;
        case 1:  rule.action = scilex::mode_action {.operation = scilex::mode_action::op::pop}; break;
        case 2:  rule.action = scilex::mode_action {.operation = scilex::mode_action::op::set, .target = "m"}; break;
        case 3:  rule.action = scilex::mode_action {.operation = scilex::mode_action::op::set, .target = "default"}; break;
        default: break;
      }
      // A predicate on the token before: one or two of the grammar's kinds, the start, an error run.
      const auto some_kinds {[&] {
                               std::vector<int> kinds;
                               for (std::size_t k {1 + draw(rng, 2)}; k > 0; --k) {
                                 const std::size_t pick {draw(rng, count + 2)};
                                 kinds.push_back(pick < count ? static_cast<int>(pick)
                                                 : pick == count ? scilex::end_of_input : scilex::error_token);
                               }
                               return kinds;
                             }};
      // Level B: a role, an extension (its continuation the rule's own pattern or another drawn one), on an
      // emitted rule only.
      std::string indentation;
      if (!rule.skip) {
        switch (draw(rng, 8)) {
          case 0:  rule.indent = scilex::indent_role::entry; indentation += " entry"; break;
          case 1:  rule.indent = scilex::indent_role::key; indentation += " key"; break;
          case 2:  rule.indent = scilex::indent_role::value; indentation += " value"; break;
          case 3:  rule.indent = scilex::indent_role::reset; indentation += " reset"; break;
          default: break;
        }
        switch (draw(rng, 6)) {
          case 0: rule.extend = scilex::extension::block; indentation += " block"; break;
          case 1: {
              rule.extend = scilex::extension::lines;
              const char* const other {pattern_pool[draw(rng, pattern_pool.size())]};
              if (draw(rng, 2) == 0) {
                try {
                  rule.continuation.emplace(other);
                  indentation += std::string {" lines continued by "} + preview(other);
                }
                catch (const real::regex_error&) {
                  indentation += " lines";
                }
              }
              else {
                indentation += " lines";
              }
              break;
            }
          default: break;
        }
      }
      std::string predicate;
      switch (draw(rng, 6)) {
        case 0:  rule.after     = some_kinds(); predicate = " after"; break;
        case 1:  rule.not_after = some_kinds(); predicate = " not_after"; break;
        default: break;
      }
      for (const int kind : rule.after.empty() ? rule.not_after : rule.after) {
        predicate += ' ' + (kind == scilex::end_of_input ? std::string {"start"} : kind == scilex::error_token ? std::string {"error"} : std::to_string(kind));
      }
      switch (draw(rng, 6)) {
        case 0:  rule.at_line_start = true; predicate += " line_start"; break;
        case 1:  rule.at_line_start = false; predicate += " not_line_start"; break;
        default: break;
      }
      out.description += "  " + std::to_string(i) + ": " + preview(pattern) + (raw ? " (bytes)" : "")
                         + (rule.skip ? " skip" : "") + (rule.in_mode.empty() ? "" : " in=" + rule.in_mode.back())
                         + (rule.action ? " action" : "") + indentation + predicate + '\n';
      out.rules.push_back(std::move(rule));
    }
    return out;
  }

  //! \brief Holds \p count random grammars from \p seed to the reference and their streams to their scans.
  void random_grammars(std::uint32_t seed,
                       std::size_t   count,
                       std::size_t&  cases,
                       int&          failures)
  {
    std::mt19937 rng {seed};
    for (std::size_t g {0}; g < count && failures < 10; ++g) {
      const std::optional<drawn_grammar> gram {draw_grammar(rng)};
      if (!gram) {
        continue;
      }
      // The second mode insignificant, or none: Level B tracks the significant modes only.
      const std::vector<std::string> insignificant {draw(rng, 3) == 0 ? std::vector<std::string> {"m"} : std::vector<std::string> {}};
      std::vector<std::string>       texts;
      for (std::size_t k {0}; k < 6; ++k) {
        std::string       text;
        const std::size_t length {draw(rng, 9)};
        for (std::size_t j {0}; j < length; ++j) {
          text += text_pool[draw(rng, text_pool.size())];
        }
        texts.push_back(std::move(text));
      }
      for (const scilex::error_policy policy : {scilex::error_policy::raise, scilex::error_policy::token}) {
        for (const scilex::column_unit unit : {scilex::column_unit::bytes, scilex::column_unit::codepoints,
                                               scilex::column_unit::utf16}) {
          for (const scilex::dfa_policy dfa : {scilex::dfa_policy::automatic, scilex::dfa_policy::requested}) {
            std::optional<scilex::lexer> lex;
            try {
              lex.emplace(gram->rules, insignificant, std::vector<std::string> {}, policy, unit, dfa);
            }
            catch (const std::invalid_argument&) {
              continue; // a transition into a mode no drawn rule is active in, or an insignificant one no rule uses
            }
            for (const std::string& text : texts) {
              cases += 2;
              const scilex::fuzz::result lexed {policy == scilex::error_policy::raise
                                                ? scilex::fuzz::check(gram->rules, *lex, text, false)
                                                : scilex::fuzz::check_recover(gram->rules, *lex, text)};
              const scilex::fuzz::result streamed {scilex::fuzz::check_stream(*lex, text)};
              for (const scilex::fuzz::result& outcome : {lexed, streamed}) {
                if (!outcome.ok) {
                  std::cerr << "FAIL [random seed " << seed << " grammar " << g << ", errors="
                            << (policy == scilex::error_policy::raise ? "raise" : "token") << ", columns="
                            << static_cast<int>(unit) << ", dfa="
                            << (dfa == scilex::dfa_policy::automatic ? "automatic" : "requested") << "] "
                            << outcome.invariant << '\n'
                            << gram->description << "  input (" << text.size() << " bytes): " << preview(text) << '\n';
                  ++failures;
                }
              }
            }
          }
        }
      }
    }
  }

  int run(std::uint32_t seed,
          std::size_t   random_count)
  {
    int         failures {0};
    std::size_t cases    {0};
    for (const grammar& gram : grammars) {
      const std::vector<scilex::rule> rules {gram.rules()};
      const scilex::lexer             lex   {gram.lexer()};
      // DFA acceleration is automatic, so the grammar's own lexer takes the DFA wherever it is exact;
      // the per-rule path is held to the same reference through a lexer that never accelerates.
      const scilex::lexer pike_lex {rules, {}, {}, scilex::error_policy::raise, scilex::column_unit::bytes,
                                    scilex::dfa_policy::requested};

      std::vector<std::string> inputs;
      inputs.emplace_back(gram.sample);
      for (std::size_t n {0}; n <= gram.sample.size(); ++n) {
        inputs.emplace_back(gram.sample.substr(0, n)); // every truncation
      }
      for (const std::string& bad : adversarial) {
        inputs.push_back(bad);
      }

      for (const std::string& input : inputs) {
        ++cases;
        const scilex::fuzz::result on_pike {scilex::fuzz::check(rules, pike_lex, input, false)};
        if (!on_pike.ok) {
          std::cerr << "FAIL [" << gram.name << " pike] " << on_pike.invariant << '\n'
                    << "  input (" << input.size() << " bytes): " << preview(input) << '\n';
          ++failures;
        }
        ++cases;
        const scilex::fuzz::result outcome {scilex::fuzz::check(rules, lex, input, gram.has_layout)};
        if (!outcome.ok) {
          std::cerr << "FAIL [" << gram.name << "] " << outcome.invariant << '\n'
                    << "  input (" << input.size() << " bytes): " << preview(input) << '\n';
          ++failures;
        }
      }

      // Error recovery (error_policy::token): the token lexer must equal the recovery reference on the
      // benign inputs above AND the dense adversarial corpus. dfa_modes = {"default"} exercises the DFA
      // scan path where the mode accelerates and Pike elsewhere — both must agree on the ERROR tokens.
      const scilex::lexer token_lex {gram.rules(), {}, {"default"}, scilex::error_policy::token};
      for (const std::string& input : inputs) {
        ++cases;
        const scilex::fuzz::result outcome {scilex::fuzz::check_recover(rules, token_lex, input)};
        if (!outcome.ok) {
          std::cerr << "FAIL [" << gram.name << " token] " << outcome.invariant << '\n'
                    << "  input (" << input.size() << " bytes): " << preview(input) << '\n';
          ++failures;
        }
      }
      for (const std::string& input : token_corpus) {
        ++cases;
        const scilex::fuzz::result outcome {scilex::fuzz::check_recover(rules, token_lex, input)};
        if (!outcome.ok) {
          std::cerr << "FAIL [" << gram.name << " token] " << outcome.invariant << '\n'
                    << "  input (" << input.size() << " bytes): " << preview(input) << '\n';
          ++failures;
        }
      }

      // The same grammar under the non-default column units (bytes is done above): the token stream
      // is unchanged; only position::column differs, and the reference counts each unit independently
      // (its own forward UTF-8 walk). Layout is checked only in the bytes pass — the indentation is
      // ASCII, so the unit does not move INDENT/DEDENT.
      for (const scilex::column_unit unit : {scilex::column_unit::codepoints, scilex::column_unit::utf16}) {
        const scilex::lexer raise_u {gram.rules(), {}, {}, scilex::error_policy::raise, unit};
        const scilex::lexer token_u {gram.rules(), {}, {"default"}, scilex::error_policy::token, unit};
        for (const std::string& input : inputs) {
          cases += 2;
          const scilex::fuzz::result r {scilex::fuzz::check(rules, raise_u, input, false)};
          if (!r.ok) {
            std::cerr << "FAIL [" << gram.name << " col] " << r.invariant << '\n';
            ++failures;
          }
          const scilex::fuzz::result t {scilex::fuzz::check_recover(rules, token_u, input)};
          if (!t.ok) {
            std::cerr << "FAIL [" << gram.name << " col token] " << t.invariant << '\n';
            ++failures;
          }
        }
        for (const std::string& input : token_corpus) {
          ++cases;
          const scilex::fuzz::result t {scilex::fuzz::check_recover(rules, token_u, input)};
          if (!t.ok) {
            std::cerr << "FAIL [" << gram.name << " col token] " << t.invariant << '\n';
            ++failures;
          }
        }
      }
    }

    // Multi-mode grammars: the per-mode dispatch vs the brute-force reference.
    for (const mode_grammar& gram : mode_grammars()) {
      const scilex::lexer lex       {gram.rules};
      const scilex::lexer pike_lex  {gram.rules, {}, {}, scilex::error_policy::raise, scilex::column_unit::bytes,
                                     scilex::dfa_policy::requested};
      const scilex::lexer token_lex {gram.rules, {}, {}, scilex::error_policy::token};
      for (const std::string_view input : gram.inputs) {
        cases += 3;
        const scilex::fuzz::result on_pike {scilex::fuzz::check(gram.rules, pike_lex, input, false)};
        if (!on_pike.ok) {
          std::cerr << "FAIL [" << gram.name << " pike] " << on_pike.invariant << '\n'
                    << "  input (" << input.size() << " bytes): " << preview(input) << '\n';
          ++failures;
        }
        const scilex::fuzz::result outcome {scilex::fuzz::check(gram.rules, lex, input, false)};
        if (!outcome.ok) {
          std::cerr << "FAIL [" << gram.name << "] " << outcome.invariant << '\n'
                    << "  input (" << input.size() << " bytes): " << preview(input) << '\n';
          ++failures;
        }
        // Recovery on the crafted #2/#3/#4 cases: a pop at the root yields an ERROR token of its bytes,
        // zero-length stays fatal (both throw together), EOF-inside-a-mode yields the zero-width ERROR —
        // the recovery reference pins it all.
        const scilex::fuzz::result recovered {scilex::fuzz::check_recover(gram.rules, token_lex, input)};
        if (!recovered.ok) {
          std::cerr << "FAIL [" << gram.name << " token] " << recovered.invariant << '\n'
                    << "  input (" << input.size() << " bytes): " << preview(input) << '\n';
          ++failures;
        }
      }
    }
    // Scaling: an input built so that a rule scans far and loses at every position must still lex in
    // linear time. 64 KiB of unterminated xml comment or CDATA openers under recovery took minutes while
    // those rules were lazy and ran on Pike; on the DFA it takes milliseconds. The 2 s bound sits two
    // orders of magnitude above the linear time and far below the quadratic one.
    for (const std::string_view unit : {std::string_view {"<!-- x>"}, std::string_view {"<![CDATA[ x>"}}) {
      for (const scilex::error_policy policy : {scilex::error_policy::raise, scilex::error_policy::token}) {
        ++cases;
        std::string input;
        while (input.size() < std::size_t {64} *1024) {
          input += unit;
        }
        const scilex::lexer lex   {scilex::examples::xml::make_rules(), {}, {}, policy};
        const auto          start {std::chrono::steady_clock::now()};
        try {
          static_cast<void>(lex.tokenize(input));
        }
        catch (const scilex::lex_error&) {
          // raise stops at the first unlexable byte; only the time matters here
        }
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds {2}) {
          std::cerr << "FAIL [xml scaling] 64 KiB of \"" << unit << "\" took over 2 s (quadratic?)\n";
          ++failures;
        }
      }
    }
    random_grammars(seed, random_count, cases, failures);
    if (failures == 0) {
      std::cout << "fuzz-check: " << cases << " cases (" << grammars.size() << " grammars x sample/truncations/adversarial, raise + token recovery, + 6 grammars with crafted inputs, + 4 scaling, + "
                << random_count << " random grammars from seed " << seed << ") — all invariants hold\n";
      return 0;
    }
    std::cerr << "fuzz-check: " << failures << " invariant violation(s)\n";
    return 1;
  }
} // namespace

int main(int    argc,
         char** argv)
{
  const auto seed         {static_cast<std::uint32_t>(argc > 1 ? std::strtoul(argv[1], nullptr, 10) : 1)};
  const auto random_count {static_cast<std::size_t>(argc > 2 ? std::strtoul(argv[2], nullptr, 10) : 400)};
  return run(seed, random_count);
}
