// Tests of `scilex::error`: every exception of the library caught as `scilex::error` and as its standard type.
#include <stdexcept>
#include <string>
#include <vector>

#include <sciforge/test/framework.hpp>
#include "scilex/grammar.hpp"
#include "scilex/layout.hpp"
#include "scilex/scilex.hpp"

namespace {
  // The message of the exception `E` (an alias of core/error.hpp), caught as scilex::error, then as `Std`.
  template <typename E, typename Std>
  bool caught_twice()
  {
    std::string first;
    try {
      throw E {"scilex::example: refused"};
    }
    catch (const scilex::error& e) {
      first = e.what();
    }
    try {
      throw E {"scilex::example: refused"};
    }
    catch (const Std& e) {
      return first == e.what() && first == "scilex::example: refused";
    }
  }

  scilex::lexer words()
  {
    return scilex::lexer({{.kind = 1, .pattern = real::regex {"[a-z]+"}}, {.kind = 2, .pattern = real::regex {"\\s+"}}});
  }
} // namespace

TEST(core_errors_are_scilex_errors_and_standard_ones)
{
  EXPECT((caught_twice<scilex::argument_error, std::invalid_argument>()));
  EXPECT((caught_twice<scilex::index_error, std::out_of_range>()));
  EXPECT((caught_twice<scilex::size_error, std::length_error>()));
  EXPECT((caught_twice<scilex::value_error, std::domain_error>()));
  EXPECT((caught_twice<scilex::large_error, std::overflow_error>()));
  EXPECT((caught_twice<scilex::exponent_error, std::range_error>()));
  EXPECT((caught_twice<scilex::state_error, std::logic_error>()));
  EXPECT((caught_twice<scilex::run_error, std::runtime_error>()));
}

TEST(what_the_library_throws_is_a_scilex_error_and_its_standard_type)
{
  // A lexical error, a layout error and a grammar error: their own classes, runtime errors, scilex::errors.
  const scilex::lexer lex {words()};
  EXPECT_THROWS(static_cast<void>(lex.tokenize("ab @")), scilex::lex_error);
  EXPECT_THROWS(static_cast<void>(lex.tokenize("ab @")), std::runtime_error);
  EXPECT_THROWS(static_cast<void>(lex.tokenize("ab @")), scilex::error);
  const scilex::lexer              lines( {{.kind = 1, .pattern = real::regex {"[a-z]+"}}, {.kind = 2, .pattern = real::regex {"\\s+"}, .skip = true}});
  const std::vector<scilex::token> uneven {lines.tokenize("a\n    b\n  c", scilex::eof_policy::append)};
  EXPECT_THROWS(static_cast<void>(scilex::layout(uneven)), scilex::layout_error);
  EXPECT_THROWS(static_cast<void>(scilex::layout(uneven)), std::runtime_error);
  EXPECT_THROWS(static_cast<void>(scilex::layout(uneven)), scilex::error);
  EXPECT_THROWS(static_cast<void>(scilex::parse_grammar("", "g.lex")), scilex::grammar_error);
  EXPECT_THROWS(static_cast<void>(scilex::parse_grammar("", "g.lex")), std::runtime_error);
  EXPECT_THROWS(static_cast<void>(scilex::parse_grammar("", "g.lex")), scilex::error);
  // A refused argument: an argument_error, an invalid_argument, a scilex::error.
  EXPECT_THROWS(static_cast<void>(lex.pike_rules("nowhere")), scilex::argument_error);
  EXPECT_THROWS(static_cast<void>(lex.pike_rules("nowhere")), std::invalid_argument);
  EXPECT_THROWS(static_cast<void>(lex.pike_rules("nowhere")), scilex::error);
  EXPECT_THROWS(scilex::lexer({{.kind = scilex::end_of_input, .pattern = real::regex {"a"}}}), scilex::error);
  // A call out of order: a state_error, a logic_error, a scilex::error.
  scilex::token_stream done {lex.stream()};
  static_cast<void>(done.finish());
  EXPECT_THROWS(static_cast<void>(done.feed("ab")), scilex::state_error);
  EXPECT_THROWS(static_cast<void>(done.feed("ab")), std::logic_error);
  EXPECT_THROWS(static_cast<void>(done.finish()), scilex::error);
}
