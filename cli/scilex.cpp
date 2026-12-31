/*!
 * \file scilex.cpp
 * \brief The `scilex` command-line lexer — SciLex as a universal tool.
 *
 * Two input modes:
 *
 *   scilex --list                      list the built-in example grammars
 *   scilex --example <lang> [file|-]   lex with a built-in grammar (its bundled
 *                                      sample if no file is given) — the showcase
 *   scilex <grammar.lex> [file|-]      lex with YOUR grammar (stdin if no file)
 *                                      — the universal lexer
 *   scilex --check                     run every example self-check (dev gate)
 *
 * Option `--layout` runs the indentation pass (emitting NEWLINE / INDENT /
 * DEDENT), and `--no-layout` keeps an example that runs it from doing so. Output is one token per line: KIND<TAB>lexeme<TAB>line:col, the
 * lexeme escaped so that a line is a token (`\\`, `\t`, `\n`, `\r`, `\xHH`).
 *
 * Grammar files (see `examples/sample.lex`) use the `.lex` format of the optional
 * `scilex/grammar.hpp` — one rule per line:
 *
 *   name<TAB>regex[<TAB>options]       (`#` comments and blank lines ignored)
 *
 * where the options are `skip`, `in=m1,m2`, one of `push=m`, `set=m`, `pop`, `after=` or
 * `not_after=`, `line_start` or `not_line_start`, and Level B's `indent=`, `extend=`, `continue=` and `fragment`; a line
 * `%insignificant m1,m2` names the modes whose tokens carry no layout (for `--layout`).
 * The lexer itself takes plain C++ rule lists; `scilex.hpp` does not include the
 * format. Built-in grammars reuse the `examples/<lang>.hpp` registry, so the
 * showcase languages are defined exactly once.
 */
#include <array>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <real/real.hpp>
#include <real/version.hpp>
#include <scilex/grammar.hpp>
#include <scilex/layout.hpp>
#include <scilex/scilex.hpp>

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

  //! \brief One registered example language: its name and reusable entry points.
  struct example
  {
    std::string_view          name;                                     //!< CLI name (`--example <name>`).
    scilex::lexer             (* make_lexer_with)(scilex::error_policy,
                                                  scilex::column_unit); //!< Builds the language's lexer under the CLI's policies.
    const char              * (*  kind_name)(int);                      //!< Names a token kind for printing.
    std::string_view          sample;                                   //!< The built-in sample document.
    bool                      (*          self_check)();                //!< Invariant self-check (true = ok).
    bool                      uses_layout;                              //!< Run the indentation layout pass.
    scilex::tab_policy        tabs;                                     //!< How the layout pass measures indentation.
  };

  // The registry. Each new language: include its header above, add one line here.
  const std::vector<example> registry {
    {"json",
     &scilex::examples::json::make_lexer_with, &scilex::examples::json::kind_name,
     scilex::examples::json::sample, &scilex::examples::json::self_check, false, scilex::tab_policy::columns},
    {"python",
     &scilex::examples::python::make_lexer_with, &scilex::examples::python::kind_name,
     scilex::examples::python::sample, &scilex::examples::python::self_check, true, scilex::tab_policy::python},
    // The Unicode-identifier variant: the SAME grammar (kind names and sample reused), only the
    // identifier rule differs — it reads café / 変数. Its self-check pins that and the DFA demote.
    {"python-unicode",
     &scilex::examples::python::make_lexer_unicode_with,
     &scilex::examples::python::kind_name, scilex::examples::python::sample,
     &scilex::examples::python::self_check_unicode, true, scilex::tab_policy::python},
    {"cpp",
     &scilex::examples::cpp::make_lexer_with, &scilex::examples::cpp::kind_name,
     scilex::examples::cpp::sample, &scilex::examples::cpp::self_check, false, scilex::tab_policy::columns},
    {"sql",
     &scilex::examples::sql::make_lexer_with, &scilex::examples::sql::kind_name,
     scilex::examples::sql::sample, &scilex::examples::sql::self_check, false, scilex::tab_policy::columns},
    {"css",
     &scilex::examples::css::make_lexer_with, &scilex::examples::css::kind_name,
     scilex::examples::css::sample, &scilex::examples::css::self_check, false, scilex::tab_policy::columns},
    {"lisp",
     &scilex::examples::lisp::make_lexer_with, &scilex::examples::lisp::kind_name,
     scilex::examples::lisp::sample, &scilex::examples::lisp::self_check, false, scilex::tab_policy::columns},
    {"fortran",
     &scilex::examples::fortran::make_lexer_with, &scilex::examples::fortran::kind_name,
     scilex::examples::fortran::sample, &scilex::examples::fortran::self_check, false, scilex::tab_policy::columns},
    {"julia",
     &scilex::examples::julia::make_lexer_with, &scilex::examples::julia::kind_name,
     scilex::examples::julia::sample, &scilex::examples::julia::self_check, false, scilex::tab_policy::columns},
    {"matlab",
     &scilex::examples::matlab::make_lexer_with, &scilex::examples::matlab::kind_name,
     scilex::examples::matlab::sample, &scilex::examples::matlab::self_check, false, scilex::tab_policy::columns},
    {"math",
     &scilex::examples::math::make_lexer_with, &scilex::examples::math::kind_name,
     scilex::examples::math::sample, &scilex::examples::math::self_check, false, scilex::tab_policy::columns},
    {"xml",
     &scilex::examples::xml::make_lexer_with, &scilex::examples::xml::kind_name,
     scilex::examples::xml::sample, &scilex::examples::xml::self_check, false, scilex::tab_policy::columns},
    {"yaml",
     &scilex::examples::yaml::make_lexer_with, &scilex::examples::yaml::kind_name,
     scilex::examples::yaml::sample, &scilex::examples::yaml::self_check, true, scilex::tab_policy::columns},
  };

  //! \brief Names a layout / end-of-input kind, or nullptr when \p kind is an
  //!        ordinary grammar kind (which the grammar's own namer handles).
  const char* layout_name(int kind)
  {
    switch (kind) {
      case scilex::end_of_input: return "EOF";
      case scilex::error_token:        return "ERROR";
      case scilex::newline:      return "NEWLINE";
      case scilex::indent:       return "INDENT";
      case scilex::dedent:       return "DEDENT";
      default:                   return nullptr;
    }
  }

  //! \brief The name of a lexer's column unit, for the output header.
  const char* column_unit_name(scilex::column_unit unit)
  {
    switch (unit) {
      case scilex::column_unit::codepoints: return "codepoints";
      case scilex::column_unit::utf16:      return "utf16";
      case scilex::column_unit::bytes:      break;
    }
    return "bytes";
  }

  //! \brief Writes \p lexeme so that it holds no tab or line break: a backslash, a tab, a line feed and a
  //!        carriage return as `\\`, `\t`, `\n`, `\r`, any other control byte as `\xHH`, every other byte
  //!        (UTF-8 included) as it is.
  void write_escaped(std::ostream&    out,
                     std::string_view lexeme)
  {
    constexpr std::string_view hex {"0123456789abcdef"};
    for (const char c : lexeme) {
      const auto byte {static_cast<unsigned char>(c)};
      if (c == '\\') {
        out << "\\\\";
      }
      else if (c == '\t') {
        out << "\\t";
      }
      else if (c == '\n') {
        out << "\\n";
      }
      else if (c == '\r') {
        out << "\\r";
      }
      else if (byte < 0x20 || byte == 0x7f) {
        out << "\\x" << hex[byte >> 4U] << hex[byte & 0xfU];
      }
      else {
        out << c;
      }
    }
  }

  //! \brief Tokenizes \p source with \p lex and prints each token as
  //!        KIND<TAB>lexeme<TAB>line:col, the lexeme escaped (\ref write_escaped). \p name_of names
  //!        ordinary kinds; layout and EOF kinds are named directly. With \p layout, runs the
  //!        indentation pass (NEWLINE / INDENT / DEDENT), measuring indentation under \p tabs, over an
  //!        EOF-terminated stream.
  void dump(const scilex::lexer&                    lex,
            std::string_view                        source,
            const std::function<const char* (int)>& name_of,
            bool                                    layout,
            scilex::tab_policy                      tabs)
  {
    // Header: positions do not carry their column unit, so the tool declares it (KIND<TAB>lexeme<TAB>
    // line:col, columns counted in the named unit).
    std::cout << "# columns: " << column_unit_name(lex.columns()) << '\n';
    const auto print = [&](const scilex::token& tok) {
                         const char* const special {layout_name(tok.kind)};
                         std::cout << (special != nullptr ? special : name_of(tok.kind)) << '\t';
                         write_escaped(std::cout, tok.lexeme);
                         std::cout << '\t' << tok.start.line << ':' << tok.start.column << '\n';
                       };
    if (layout) {
      const std::vector<scilex::token> flat {lex.tokenize(source, scilex::eof_policy::append)};
      // Policy-aware: an insignificant mode (e.g. YAML flow) adds no layout structure.
      for (const scilex::token& tok : scilex::layout(flat, source, tabs, lex.mode_significant(), lex.layout_roles())) {
        print(tok);
      }
    }
    else {
      for (const scilex::token& tok : lex.scan(source)) {
        print(tok);
      }
    }
  }

  //! \brief Closes a `std::FILE*` on scope exit (stateless deleter avoids GCC `-Wignored-attributes` on `fclose`).
  struct file_closer
  {
    void operator()(std::FILE* handle) const noexcept
    {
      static_cast<void>(std::fclose(handle));
    }
  };

  //! \brief Reads all of \p in into a string, throwing when a read error occurs.
  std::string read_all(std::FILE*       in,
                       std::string_view label)
  {
    std::string             text;
    std::array<char, 65536> chunk {};
    while (true) {
      const std::size_t got {std::fread(chunk.data(), 1, chunk.size(), in)};
      text.append(chunk.data(), got);
      if (got < chunk.size()) {
        if (std::ferror(in) != 0) {
          throw std::runtime_error(std::string {label} + ": cannot read input");
        }
        return text;
      }
    }
  }

  //! \brief Reads input: stdin when \p path is empty or "-", else the named file.
  std::string read_input(std::string_view path)
  {
    if (path.empty() || path == "-") {
      return read_all(stdin, "standard input");
    }
    std::error_code failed;
    if (std::filesystem::is_directory(std::filesystem::path {path}, failed)) {
      throw std::runtime_error(std::string {path} + ": is a directory, not an input file");
    }
    const std::string                             name {path};
    const std::unique_ptr<std::FILE, file_closer> file {std::fopen(name.c_str(), "rb")};
    if (!file) {
      throw std::runtime_error(name + ": cannot open input file");
    }
    return read_all(file.get(), path);
  }

  //! \brief The most positional arguments \p command takes, itself included.
  std::size_t most_arguments(std::string_view command)
  {
    if (command == "--example") {
      return 3; // --example <lang> [file|-]
    }
    if (command == "--version" || command == "--help" || command == "-h" || command == "--list" || command == "--check") {
      return 1;
    }
    return 2; // <grammar.lex> [file|-]
  }

  //! \brief Whether \p arg is one of the commands that come first (`--list`, `--example`, ...).
  bool is_command(std::string_view arg)
  {
    return arg == "--version" || arg == "--help" || arg == "-h" || arg == "--list" || arg == "--check" || arg == "--example";
  }

  const example* find(std::string_view name)
  {
    for (const example& entry : registry) {
      if (entry.name == name) {
        return &entry;
      }
    }
    return nullptr;
  }

  int list()
  {
    for (const example& entry : registry) {
      std::cout << entry.name << '\n';
    }
    return 0;
  }

  int check()
  {
    bool ok {true};
    for (const example& entry : registry) {
      if (!entry.self_check()) {
        std::cerr << entry.name << ": self-check failed\n";
        ok = false;
      }
    }
    return ok ? 0 : 1;
  }

  void usage(std::ostream& out)
  {
    out << "usage:\n"
        << "  scilex --list                     list the built-in example grammars\n"
        << "  scilex --example <lang> [file|-]  lex with a built-in grammar (its sample if no file)\n"
        << "  scilex <grammar.lex> [file|-]     lex with your grammar (stdin if no file)\n"
        << "  scilex --check                    run every example self-check\n"
        << "  scilex --version                  print SciLex's version and the REAL it was built with\n"
        << "options:\n"
        << "  --layout                          emit indentation tokens (NEWLINE / INDENT / DEDENT)\n"
        << "  --no-layout                       emit the lexer's tokens alone, even for an example that lays out\n"
        << "  --errors=token                    recover from unlexable bytes (emit ERROR tokens; default: raise)\n"
        << "  --columns=bytes|codepoints|utf16  unit for token columns (default: bytes)\n"
        << "grammar file: one rule per line   name<TAB>regex[<TAB>options]   ('#' comments, blank lines ok)\n"
        << "  options (space-separated):      skip, in=m1,m2, one of push=m, set=m, pop, after=A,B or not_after=A,B,\n"
        << "                                  line_start or not_line_start,\n"
        << "                                  indent=entry|key|value|reset, extend=block|lines, continue=N, fragment\n"
        << "  directive line:                 %insignificant m1,m2   (modes without layout, for --layout)\n"
        << "output: one token per line        KIND<TAB>lexeme<TAB>line:col\n"
        << "  the lexeme escaped:             \\\\ \\t \\n \\r, other control bytes as \\xHH\n";
  }

  //! \brief Lexes with a built-in grammar (`--example <lang> [file|-]`).
  int run_example(const std::vector<std::string_view>& args,
                  std::optional<bool>                  layout,
                  scilex::error_policy                 errors,
                  scilex::column_unit                  columns)
  {
    if (args.size() < 2) {
      std::cerr << "scilex --example needs a language (try --list)\n";
      return 2;
    }
    const example* const lang {find(args[1])};
    if (lang == nullptr) {
      std::cerr << "unknown example grammar: " << args[1] << " (try --list)\n";
      return 2;
    }
    // The grammar's own lexer, with its layout and DFA configuration, under the requested policies.
    const scilex::lexer lex    {lang->make_lexer_with(errors, columns)};
    const std::string   source {args.size() >= 3 ? read_input(args[2]) : std::string {lang->sample}};
    dump(lex, source, [lang](int kind) {
           return lang->kind_name(kind);
         }, layout.value_or(lang->uses_layout), lang->tabs);
    return 0;
  }

  //! \brief Lexes with a user grammar file (`<grammar.lex> [file|-]`).
  int run_grammar(const std::vector<std::string_view>& args,
                  bool                                 layout,
                  scilex::error_policy                 errors,
                  scilex::column_unit                  columns)
  {
    const std::string path {args[0]};
    scilex::grammar   parsed;
    try {
      parsed = scilex::load_grammar(path);
    }
    catch (const scilex::grammar_error& error) {
      if (error.line() == 0 && error.cause() == "cannot open grammar file") {
        throw std::runtime_error(std::string(error.what())
                                 + " (for a built-in grammar use --example; --list shows them)");
      }
      throw;
    }
    const std::vector<std::string> names  {std::move(parsed.names)};
    const scilex::lexer            lex    {std::move(parsed.rules), std::move(parsed.insignificant_modes), {}, errors, columns};
    const std::string              source {read_input(args.size() >= 2 ? args[1] : std::string_view {"-"})};
    dump(lex, source, [&names](int kind) {
           return (kind >= 0 && static_cast<std::size_t>(kind) < names.size())
                  ? names[static_cast<std::size_t>(kind)].c_str()
                  : "?";
         }, layout, scilex::tab_policy::columns);
    return 0;
  }

  //! \brief Runs \p command; the exit status, the errors reported on stderr.
  int run(std::string_view                     command,
          const std::vector<std::string_view>& args,
          std::optional<bool>                  layout,
          scilex::error_policy                 errors,
          scilex::column_unit                  columns)
  {
    try {
      if (command == "--version") {
        std::cout << "scilex " << SCILEX_VERSION_STRING << " (REAL " << REAL_VERSION_STRING << ")\n";
        return 0;
      }
      if (command == "--help" || command == "-h") {
        usage(std::cout);
        return 0;
      }
      if (command == "--list") {
        return list();
      }
      if (command == "--check") {
        return check();
      }
      if (command == "--example") {
        return run_example(args, layout, errors, columns);
      }
      return run_grammar(args, layout.value_or(false), errors, columns);
    }
    catch (const scilex::lex_error& error) {
      std::cerr << "lex error at " << error.where().line << ':' << error.where().column << ": " << error.what()
                << '\n';
      return 1;
    }
    catch (const scilex::layout_error& error) {
      std::cerr << "layout error at " << error.where().line << ':' << error.where().column << ": " << error.what()
                << '\n';
      return 1;
    }
    catch (const std::exception& error) {
      std::cerr << "error: " << error.what() << '\n';
      return 1;
    }
  }
} // namespace

int main(int    argc,
         char** argv)
{
  std::vector<std::string_view> args;
  std::optional<bool>           layout  {}; // unset: the example's own choice, or none for a grammar file
  scilex::error_policy          errors  {scilex::error_policy::raise};
  scilex::column_unit           columns {scilex::column_unit::bytes};
  for (int i {1}; i < argc; ++i) {
    const std::string_view arg {argv[i]};
    if (arg == "--layout") {
      layout = true;
    }
    else if (arg == "--no-layout") {
      layout = false;
    }
    else if (arg == "--errors=token") {
      errors = scilex::error_policy::token;
    }
    else if (arg == "--errors=raise") {
      errors = scilex::error_policy::raise;
    }
    else if (arg == "--columns=bytes") {
      columns = scilex::column_unit::bytes;
    }
    else if (arg == "--columns=codepoints") {
      columns = scilex::column_unit::codepoints;
    }
    else if (arg == "--columns=utf16") {
      columns = scilex::column_unit::utf16;
    }
    else if (arg.size() > 1 && arg.front() == '-' && !(args.empty() && is_command(arg))) {
      // A misspelt option, or a command out of its place: refused rather than read as a file name.
      std::cerr << "scilex: unknown option or misplaced command: " << arg << " (try --help)\n";
      return 2;
    }
    else {
      args.push_back(arg);
    }
  }
  if (args.empty()) {
    usage(std::cerr);
    return 2;
  }

  const std::string_view command {args[0]};
  if (args.size() > most_arguments(command)) {
    std::cerr << "scilex: too many arguments, from " << args[most_arguments(command)] << " on (try --help)\n";
    return 2;
  }
  const int status {run(command, args, layout, errors, columns)};
  // A failed write (a full disk, a closed pipe) is a failure, not a success with a truncated output.
  if (!(std::cout << std::flush)) {
    std::cerr << "error: cannot write the output\n";
    return 1;
  }
  return status;
}
