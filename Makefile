# Thin orchestrator over CMake (build/test/sanitize/coverage) and the QA tools
# (clang-tidy, doxygen, uncrustify). CMake owns all compilation policy
# (CMakeLists.txt); this file only wires the frequent commands.
#
# Override the compiler with CXX on the command line, e.g.
#   make test CXX=g++-14
# Switching compilers reuses a cached build dir, so run `make clean` first.
#
# SciLex depends on REAL's headers. REAL_INCLUDE points at them.
# When cloning the repo, the common name is "real-regex" (to match the GitHub repo).
# The default below is the maintainer's local layout. Override with
#   make ... REAL_INCLUDE=/path/to/real-regex/include
# or use FETCH=1 for CI. Use `python -c "import real; print(real.get_include())"`
# when REAL is installed.

CMAKE  ?= cmake
CTEST  ?= ctest
BUILD  := build
PYTHON ?= python3
# SciForge owns the shared, dev-only benchmark substrate (sciforge.bench), in its python/ dir.
# Same sibling default as SCIFORGE_INCLUDE/_LINT; never a build/runtime dep, never shipped.
SCIFORGE_PYTHON ?= ../sciforge/python
# Append the SciForge sibling so the benchmark can `import sciforge.bench` (compare/verdict/stats).
PYRUN  := PYTHONPATH=$(CURDIR)/python:$(abspath $(SCIFORGE_PYTHON)) $(PYTHON)
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
# Parallelism: detected core count (override with JOBS=N).
JOBS   ?= $(shell sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)

REAL_INCLUDE ?= $(CURDIR)/../real-regex/include  # common names: real-regex, real, real-regex

ifeq ($(origin CXX),command line)
CMAKE_CXX := -DCMAKE_CXX_COMPILER=$(CXX)
endif

CMAKE_REAL   := -DSCILEX_REAL_INCLUDE=$(REAL_INCLUDE)
# FETCH=1 fetches REAL via FetchContent instead of the sibling dir (for CI /
# reproducible builds); the fetched include overrides the path above.
ifeq ($(FETCH),1)
CMAKE_REAL += -DSCILEX_FETCH_DEPS=ON
endif
CXXSTD       := -std=c++20
# The family's warnings (norm Q16), the test build's in CMakeLists.txt: every C++ program built here is held to them.
STRICT ?= -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Werror
# REAL is a dependency: include it as a system header so the linters analyze
# SciLex's own code only (REAL passes its own gates).
INCLUDES     := -Iinclude -isystem $(REAL_INCLUDE)
# The test harness (framework.hpp) is owned by SciForge; the test TUs include
# it as <sciforge/test/framework.hpp>. clang-tidy (make lint) needs that path too.
SCIFORGE_INCLUDE ?= ../sciforge/include
# SciForge also owns the shared lint config (the MISRA base + uncrustify.cfg), in
# its lint/ dir. Same sibling default; CI checks SciForge out alongside as ../sciforge.
SCIFORGE_LINT ?= ../sciforge/lint
SCIFORGE_TOOLS ?= ../sciforge/tools
FORMAT_FILES := $(shell find include tests examples fuzz benchmarks cli -name '*.hpp' -o -name '*.cpp')

.PHONY: all build test headers-alone actionlint core-check fuzz-long python-oracle cpp-oracle xml-oracle css-oracle yaml-oracle julia-oracle oracle-venv sanitize coverage coverage-build coverage-html python-stubtest \
        lint misra doc doc-no-coverage doc-check format format-check full-local-gate lint-gate stubtest-gate test-gcc release-bump bench-stamp-check \
        python python-test bench bench-lex bench-fuzz cli example doc-xml docs-venv docs-site docs-site-gate sabotage-help check-sabotage fuzz-check tsan exhaustive-lex check-pins fuzz version-check install install-smoke uninstall install-cli uninstall-cli release clean help

.DEFAULT_GOAL := help

help:
	@echo "SciLex — build orchestrator (CMake + QA tools)"
	@echo ""
	@echo "  make build      Configure and build the test binary (CMake)"
	@echo "  make test       Build and run the test suite (ctest)"
	@echo "  make sanitize   Build and run the tests under ASan + UBSan"
	@echo "  make coverage   Line-coverage text summary + HTML report"
	@echo "  make lint       clang-tidy over the test sources"
	@echo "  make misra      MISRA C++:2023-oriented analysis"
	@echo "  make doc        Generate API reference (Doxygen) with embedded coverage"
	@echo "  make doc-no-coverage  Generate API reference without coverage report"
	@echo "  make format     Uncrustify, in place"
	@echo "  make format-check  Uncrustify, dry-run, exits non-zero on diff"
	@echo "  make python     Build the Python extension in place (abi3)"
	@echo "  make python-test  Run the Python binding test suite"
	@echo "  make bench      C++ per-grammar throughput + Python re comparison (informational)"
	@echo "  make bench-lex  C++ per-grammar engine throughput only, MB/s (informational)"
	@echo "  make bench-fuzz Drawn rule sets and inputs vs re, answers checked first (informational)"
	@echo "  make cli        Build the scilex command-line lexer (cli/scilex.cpp)"
	@echo "  make example    Build the CLI and run every example self-check (gate)"
	@echo "  make fuzz-check Deterministic lexer-oracle gate (property invariants)"
	@echo "  make fuzz       libFuzzer robustness fuzzing of the lexer (Clang; FUZZ_TIME=secs)"
	@echo "  make version-check  Assert pyproject = __init__ = CMake-derived version"
	@echo "  make check-commit  Before each commit: format, versions, pins, symbols, the suite under coverage at 100 %"
	@echo "  make check-push    Before each push: the above, docs, MISRA, examples, every oracle, fuzz, Python, lint, g++, sanitizers"
	@echo "  make check-release Before each release: the push tier"
	@echo "  make full-local-gate  The push tier, by its former name"
	@echo "  make install    Install the Python package (pip)"
	@echo "  make install-cli  Install the scilex CLI to PREFIX/bin (opt-in; DESTDIR-aware)"
	@echo "  make uninstall  Uninstall the Python package (pip)"
	@echo "  make release    Cut a calendar-versioned release (tag + push)"
	@echo "  make clean      Remove build artifacts"
	@echo ""
	@echo "  Override the compiler:   make test CXX=g++-14"
	@echo "  Override REAL's headers: make test REAL_INCLUDE=/path/to/real/include"

all: build

# --- build / test (delegated to CMake) ------------------------------------

build:
	$(CMAKE) -S . -B $(BUILD) $(CMAKE_CXX) $(CMAKE_REAL) -DCMAKE_BUILD_TYPE=Release
	$(CMAKE) --build $(BUILD) --parallel $(JOBS)

test: build
	$(CTEST) --test-dir $(BUILD) --output-on-failure

sanitize:
	$(CMAKE) -S . -B $(BUILD)/sanitize $(CMAKE_CXX) $(CMAKE_REAL) -DSCILEX_SANITIZE=ON
	$(CMAKE) --build $(BUILD)/sanitize --parallel $(JOBS)
	$(CTEST) --test-dir $(BUILD)/sanitize --output-on-failure

# Coverage uses LLVM source-based instrumentation, so it pins a Clang
# toolchain end to end. On macOS the Apple toolchain is required (Homebrew
# clang links a profile runtime its llvm-profdata cannot read).
ifeq ($(shell uname -s),Darwin)
COV_CXX  ?= /usr/bin/clang++
PROFDATA ?= xcrun llvm-profdata
LLVM_COV ?= xcrun llvm-cov
else
COV_CXX  ?= clang++
PROFDATA ?= llvm-profdata
LLVM_COV ?= llvm-cov
endif
COV_DIR  := $(BUILD)/coverage

coverage-build:
	$(CMAKE) -S . -B $(COV_DIR) $(CMAKE_REAL) -DSCILEX_COVERAGE=ON -DCMAKE_CXX_COMPILER=$(COV_CXX)
	$(CMAKE) --build $(COV_DIR) --parallel $(JOBS)
	LLVM_PROFILE_FILE=$(COV_DIR)/tests.profraw $(COV_DIR)/scilex_tests_bin
	$(PROFDATA) merge -sparse $(COV_DIR)/tests.profraw -o $(COV_DIR)/tests.profdata

coverage: coverage-build
	$(LLVM_COV) report $(COV_DIR)/scilex_tests_bin -instr-profile=$(COV_DIR)/tests.profdata \
	    $(CURDIR)/include
	$(LLVM_COV) show $(COV_DIR)/scilex_tests_bin -instr-profile=$(COV_DIR)/tests.profdata \
	    -format=html -output-dir=$(COV_DIR)/html -show-line-counts-or-regions
	@grep -q "SciLex dark-coverage theme" $(COV_DIR)/html/style.css 2>/dev/null || \
	    cat docs/coverage-style.css >> $(COV_DIR)/html/style.css
	@python3 tools/anonymize_coverage_html.py $(COV_DIR)/html $(CURDIR),scilex \
	    $(abspath $(CURDIR)/../sciforge),sciforge $(abspath $(CURDIR)/../real-regex),real-regex
	@echo "HTML coverage report: $(COV_DIR)/html/index.html"

# The sabotage harness (tools/sabotage.py): break one exact thing, run one exact check, put it back,
# rebuilding the extension module around a header or binding change. check-sabotage runs its
# self-test: the artifact map, the rebuild before the check and after the revert, and SIGTERM.
sabotage-help:
	@python3 tools/sabotage.py --help

check-sabotage:
	@python3 tools/sabotage.py --self-test

# The coverage bar the local gate and CI share: every dimension of the TOTAL row at 100%.
coverage-html:
	@mkdir -p $(COV_DIR)
	@$(MAKE) --silent coverage-build > $(COV_DIR)/build.log 2>&1 || (cat $(COV_DIR)/build.log; exit 1)
	@$(LLVM_COV) show $(COV_DIR)/scilex_tests_bin -instr-profile=$(COV_DIR)/tests.profdata \
	    -format=html -output-dir=$(COV_DIR)/html -show-line-counts-or-regions
	@grep -q "SciLex dark-coverage theme" $(COV_DIR)/html/style.css 2>/dev/null || \
	    cat docs/coverage-style.css >> $(COV_DIR)/html/style.css
	@python3 tools/anonymize_coverage_html.py $(COV_DIR)/html $(CURDIR),scilex \
	    $(abspath $(CURDIR)/../sciforge),sciforge $(abspath $(CURDIR)/../real-regex),real-regex
	@echo "HTML coverage report: $(COV_DIR)/html/index.html"

# --- QA tools (wrappers; no compilation policy here) ----------------------

# Shipped headers must not hash memory through libc++'s std::hash / std::unordered_*: their out-of-line
# __hash_memory symbol (LLVM 19+) fails to resolve against an older runtime libc++ — a toolchain drift that
# is invisible on the build machine and bit real-regex's trie memo. Use in-house hashing or sorted vectors.
symbol-hygiene:
	@! grep -rnE 'std::hash<|std::unordered_(map|set)<' include/scilex/ \
	  || { echo "symbol-hygiene: std::hash / std::unordered_* in a shipped header (see design.dox)"; exit 1; }

# Each shipped header compiles alone, under each compiler, with the family's warnings: a header that leans on another
# for an include of its own fails here, before a user includes it first.
HEADERS_ALONE_CXX ?= clang++ g++
ALONE_HEADERS     := $(patsubst include/%,%,$(shell find include/scilex -name '*.hpp' | sort))

headers-alone:
	@for h in $(ALONE_HEADERS); do for c in $(HEADERS_ALONE_CXX); do \
	  out=$$(printf '#include <%s>\n' "$$h" | $$c $(CXXSTD) $(STRICT) -fsyntax-only $(INCLUDES) -x c++ - 2>&1) \
	    || { echo "$$out"; echo "headers-alone: $$h does not compile alone ($$c)"; exit 1; }; \
	done; done
	@echo "headers-alone: each of the $(words $(ALONE_HEADERS)) headers compiles alone ($(HEADERS_ALONE_CXX))"

actionlint:
	actionlint .github/workflows/*.yml

# include/scilex/core/ is SciForge's core/, written by its tools/sync_core.py: a copy changed here, or a source changed
# there without a sync, fails. It needs the SciForge checkout and no network.
core-check:
	python3 $(SCIFORGE_TOOLS)/sync_core.py scilex include --check

lint:
	@ls tests/*.cpp tests/tsan/*.cpp | xargs -P $(JOBS) -I{} $(LINT_TIDY) {} -- $(CXXSTD) $(INCLUDES) -I$(SCIFORGE_INCLUDE) -Ifuzz -Iexamples

# The clang-tidy CI pins, named in SciForge's lint/misra.mk (MISRA_TIDY, MISRA_TIDY_CHECK).
include $(SCIFORGE_LINT)/misra.mk
# lint takes the clang-tidy MISRA pins (clang-tidy-18 where it is installed), not whatever `clang-tidy` is first in PATH.
LINT_TIDY ?= $(MISRA_TIDY)
misra:
	mkdir -p $(BUILD)
	printf '#include <scilex/scilex.hpp>\nint main(){ try { const scilex::lexer l({{0, real::regex("a")}}); return l.tokenize("a").size() == 1 ? 0 : 1; } catch (...) { return 2; } }\n' > $(BUILD)/misra_tu.cpp
	@$(MISRA_TIDY_CHECK)
	$(MISRA_TIDY) --config-file=$(SCIFORGE_LINT)/clang-tidy-misra \
	    --header-filter='include/scilex/.*' \
	    $(BUILD)/misra_tu.cpp -- $(CXXSTD) $(INCLUDES)

doc: coverage-html
	rm -rf $(BUILD)/doc/html
	mkdir -p $(BUILD)/doc
	doxygen Doxyfile
	@rm -rf $(BUILD)/doc/html/coverage
	@cp -R $(COV_DIR)/html $(BUILD)/doc/html/coverage
	@! grep -rlE '/Users/|/home/runner/' $(BUILD)/doc/html | head -3 | grep . \
	  || { echo "doc: a machine-local path is about to be published (above)"; exit 1; }
	@echo "API reference: $(BUILD)/doc/html/index.html"

doc-no-coverage:
	mkdir -p $(BUILD)/doc
	doxygen Doxyfile
	@echo "API reference: $(BUILD)/doc/html/index.html"

# The Sphinx site (docs/site): guides, the C++ reference through Breathe from Doxygen's XML, the Python
# reference from the built extension's docstrings, with the Doxygen pages under api/ and the coverage
# report under api/coverage/. The toolchain is docs/requirements.txt, installed into DOCS_VENV.
DOCS_VENV   ?= $(BUILD)/.venv-docs
SPHINXBUILD ?= $(DOCS_VENV)/bin/sphinx-build

docs-venv:
	@test -x $(SPHINXBUILD) || { python3 -m venv $(DOCS_VENV) && $(DOCS_VENV)/bin/pip install -q -r docs/requirements.txt; }

# The XML Breathe reads, from the Doxyfile with HTML off. Its own pass, quiet and not failing: its
# only warnings are the documentation's references to private members, which the XML output cannot
# resolve, and the strict HTML pass (doc-no-coverage, WARN_AS_ERROR) reads the same sources.
doc-xml:
	@mkdir -p $(BUILD)/doc
	@( cat Doxyfile; printf 'GENERATE_HTML = NO\nGENERATE_XML = YES\nXML_OUTPUT = xml\nWARN_AS_ERROR = NO\nQUIET = YES\n' ) | doxygen - >/dev/null 2>&1
	@echo "doc-xml: $(BUILD)/doc/xml"

docs-site: docs-venv python doc doc-xml
	rm -rf $(BUILD)/site
	PYTHONPATH=python $(SPHINXBUILD) -q -b html -d $(BUILD)/site/doctrees docs/site $(BUILD)/site/html
	@rm -rf $(BUILD)/site/html/.doctrees $(BUILD)/site/html/api
	@cp -R $(BUILD)/doc/html $(BUILD)/site/html/api
	@! grep -rlE '/Users/|/home/runner/' $(BUILD)/site/html | head -3 | grep . \
	  || { echo "docs-site: a machine-local path is about to be published (above)"; exit 1; }
	@echo "docs-site: $(BUILD)/site/html/index.html"

# The site's gate: every Sphinx warning fatal (and all of them reported), then every shown Python
# example run as a doctest. Needs no coverage build: the Doxygen XML is enough.
docs-site-gate: docs-venv python doc-no-coverage doc-xml
	rm -rf $(BUILD)/site-gate
	PYTHONPATH=python $(SPHINXBUILD) -q -W --keep-going -b html -d $(BUILD)/site-gate/doctrees docs/site $(BUILD)/site-gate/html
	@python3 tools/check_site_examples.py --self-test
	@PYTHONPATH=python python3 tools/check_site_examples.py

format:
	uncrustify -c $(SCIFORGE_LINT)/uncrustify.cfg --replace --no-backup $(FORMAT_FILES)

# Python binding: an abi3 CPython extension (Limited API) over the C++ lexer.
# Build against $(REAL_INCLUDE) (the sibling by default) via SCILEX_REAL_INCLUDE, so
# local co-development uses the current REAL headers — not a stale installed package.
# A wheel/pip build (no env set) resolves REAL through setup.py instead.
# --force: the extension depends on REAL's *headers*, which setuptools does not track, so a bump of
# the pinned real (or an edit to a sibling checkout) must not leave a stale .so behind — that would
# silently run old semantics and false-pass the tests (the stale-REAL guard in tests/_realpin.py is
# the second net). Always rebuild.
python:
	SCIFORGE_INCLUDE=$(SCIFORGE_INCLUDE) SCILEX_REAL_INCLUDE=$(REAL_INCLUDE) $(PYTHON) setup.py -q build_ext --inplace --force

python-test: python
	$(PYRUN) -m unittest discover -s python/tests

# The stub is checked against the runtime surface (mypy.stubtest): a property or function added to the
# binding and not to scilex/__init__.pyi fails here. MYPY_PYTHON carries mypy.
MYPY_PYTHON ?= $(PYTHON)
python-stubtest: python
	PYTHONPATH=python $(MYPY_PYTHON) -m mypy.stubtest scilex

# Wall-time micro-benchmarks vs Python's re (informational; never gated). See BENCHMARKS.md.
# C++ per-grammar engine throughput (MB/s) on the example grammars, scaled to
# steady state. Standalone (no Python build); informational, never gated.
bench-lex:
	@mkdir -p $(BUILD)/benchmarks
	c++ $(CXXSTD) -O2 $(STRICT) $(INCLUDES) -I$(SCIFORGE_INCLUDE) -Iexamples benchmarks/bench_lex.cpp -o $(BUILD)/benchmarks/bench_lex
	$(PYRUN) benchmarks/bench_lex.py $(BUILD)/benchmarks/bench_lex

# Drawn lexers against re: random rule sets and inputs, answers checked against the longest match first, the
# distribution of the ratios (CASES, SEED, LARGEST). Informational only — never part of full-local-gate.
bench-fuzz: python
	$(PYRUN) benchmarks/bench_fuzz.py --cases $(or $(CASES),300) --seed $(or $(SEED),20261021) \
	    --largest $(or $(LARGEST),65536) --json $(BUILD)/bench-fuzz.json

# The full benchmark picture: the C++ engine throughput first, then the Python
# binding versus re. Informational only — never part of full-local-gate.
bench: bench-lex python
	$(PYRUN) benchmarks/bench.py

# Builds the scilex CLI (cli/scilex.cpp). The example grammars live in reusable
# headers (examples/<lang>.hpp, namespace scilex::examples::<lang>) so the CLI,
# bench, and fuzzer all share them; the CLI reuses that same registry for its
# built-in --example grammars, and parses user .lex files for everything else.
# Compiled under -Werror.
cli:
	@mkdir -p $(BUILD)/bin
	c++ $(CXXSTD) -O2 $(STRICT) $(INCLUDES) -Iexamples cli/scilex.cpp -o $(BUILD)/bin/scilex
	@echo "cli: built $(BUILD)/bin/scilex"

# The example gate: build the CLI, then run every grammar's self-check through
# `scilex --check`. A failing self-check fails the gate.
example: cli
	@$(BUILD)/bin/scilex --check
	@printf 'café' | $(BUILD)/bin/scilex examples/unicode_ident.lex - | grep -q '^IDENT	café' \
	  && echo "  .lex bare \\w+ reads a Unicode identifier: café -> IDENT" \
	  || { echo "FAIL: examples/unicode_ident.lex did not lex café as one IDENT"; exit 1; }
	@mkdir -p $(BUILD)/cli-errors
	@printf 'num\t[0-9]+\n  word\tab(c\n' > $(BUILD)/cli-errors/bad.lex
	@out="$$($(BUILD)/bin/scilex $(BUILD)/cli-errors/bad.lex - </dev/null 2>&1)"; code=$$?; \
	 test $$code -ne 0 && printf '%s\n' "$$out" | grep -q 'bad.lex:2:10: invalid regex: missing )' \
	  && echo "  an invalid regex is reported at its column in the line (2:10), cause without prefix" \
	  || { echo "FAIL: invalid-regex report was: $$out (exit $$code)"; exit 1; }
	@printf 'num\t[0-9]+\n' > $(BUILD)/cli-errors/num.lex
	@out="$$(printf '12x' | $(BUILD)/bin/scilex $(BUILD)/cli-errors/num.lex - 2>&1)"; code=$$?; \
	 test $$code -ne 0 && printf '%s\n' "$$out" | grep -q "^lex error at 1:3: no rule matches" \
	  && echo "  a lex error names its position and its cause" \
	  || { echo "FAIL: lex-error report was: $$out (exit $$code)"; exit 1; }
	@out="$$(printf 'a: {b: 1,\n   c: 2}\nd: 3\n' | $(BUILD)/bin/scilex --example yaml --errors=token - 2>&1)"; \
	 printf '%s\n' "$$out" | grep -qE '^(INDENT|DEDENT)' \
	  && { echo "FAIL: --errors=token dropped the yaml grammar's insignificant flow mode: $$out"; exit 1; } \
	  || echo "  --errors=token keeps an example grammar's layout policy (a multi-line flow adds no INDENT)"
	@c++ $(CXXSTD) -O2 $(STRICT) $(INCLUDES) examples/cpp/quickstart.cpp -o $(BUILD)/bin/quickstart
	@out="$$($(BUILD)/bin/quickstart)"; test "$$out" = "$$(printf '1 if\n2 x\n4 +\n3 42')" \
	  && echo "  the README quickstart compiles and lexes 'if x + 42' into its four tokens" \
	  || { echo "FAIL: examples/cpp/quickstart.cpp printed: $$out"; exit 1; }
	@python3 tools/check_readme_quickstart.py --self-test && python3 tools/check_readme_quickstart.py
	@python3 -c "import sys; s=open('README.md').read(); i=s.index('A modal grammar reads the same way'); \
	  block=s[i:].split('\n\n',2)[1]; sys.stdout.write(''.join(l[4:]+'\n' for l in block.split('\n')))" \
	  > $(BUILD)/cli-errors/readme_modal.lex
	@out="$$(printf 'say "a \\"b\\" c" now' | $(BUILD)/bin/scilex $(BUILD)/cli-errors/readme_modal.lex - 2>&1)"; \
	 printf '%s\n' "$$out" | grep -q '^ESCAPE	\\\\"	1:8' && printf '%s\n' "$$out" | grep -q '^END	"	1:15' \
	 && printf '%s\n' "$$out" | grep -q '^IDENT	now	1:17' \
	  && echo "  the README's modal .lex grammar enters and leaves its string mode, escapes included" \
	  || { echo "FAIL: the README's modal grammar lexed: $$out"; exit 1; }
	@printf 'S\t"[^"]*"\nW\t\\s+\n' > $(BUILD)/cli-errors/escape.lex
	@out="$$(printf '"a\tb\\c"\n\001' | $(BUILD)/bin/scilex $(BUILD)/cli-errors/escape.lex --errors=token - 2>&1)"; \
	 test "$$out" = "$$(printf '# columns: bytes\nS\t"a\\tb\\\\c"\t1:1\nW\t\\n\t1:8\nERROR\t\\x01\t2:1')" \
	  && echo "  a lexeme's tab, line feed, backslash and control byte are escaped: one token per line" \
	  || { echo "FAIL: escaped output was: $$out"; exit 1; }
	@out="$$(printf 'if x:\n\tif y:\n        z\n' | $(BUILD)/bin/scilex --example python - 2>&1)"; code=$$?; \
	 test $$code -ne 0 && printf '%s\n' "$$out" | grep -q '^layout error at 3:9: inconsistent use of tabs and spaces' \
	  && echo "  --example python measures indentation as CPython does, and a layout error names its position" \
	  || { echo "FAIL: python tab/space report was: $$out (exit $$code)"; exit 1; }
	@printf 'A\ta\tpush=zz\n' > $(BUILD)/cli-errors/typo.lex
	@out="$$($(BUILD)/bin/scilex $(BUILD)/cli-errors/typo.lex - </dev/null 2>&1)"; code=$$?; \
	 test $$code -ne 0 && printf '%s\n' "$$out" | grep -q "typo.lex:1:5: no rule is active in mode 'zz'" \
	  && echo "  a push= into a mode with no rule is reported at its line and column" \
	  || { echo "FAIL: push-typo report was: $$out (exit $$code)"; exit 1; }
	@$(BUILD)/bin/scilex --version | grep -qE '^scilex [0-9]+\.[0-9]+\.[0-9]+ \(REAL [0-9]+\.[0-9]+\.[0-9]+\)$$' \
	  && echo "  --version names SciLex's version and the REAL it was built with" \
	  || { echo "FAIL: scilex --version printed: $$($(BUILD)/bin/scilex --version)"; exit 1; }
	@out="$$($(BUILD)/bin/scilex --example python - --layot </dev/null 2>&1)"; code=$$?; \
	 test $$code -eq 2 && printf '%s\n' "$$out" | grep -q 'unknown option or misplaced command: --layot' \
	  && echo "  a misspelt option is refused with status 2, not read as a file name" \
	  || { echo "FAIL: --layot gave: $$out (exit $$code)"; exit 1; }
	@out="$$($(BUILD)/bin/scilex --list extra 2>&1)"; code=$$?; \
	 test $$code -eq 2 && printf '%s\n' "$$out" | grep -q 'too many arguments, from extra on' \
	  && echo "  an argument past what the command takes is refused with status 2" \
	  || { echo "FAIL: --list extra gave: $$out (exit $$code)"; exit 1; }
	@out="$$($(BUILD)/bin/scilex --example python $(BUILD) 2>&1)"; code=$$?; \
	 test $$code -eq 1 && printf '%s\n' "$$out" | grep -q 'is a directory, not an input file' \
	  && echo "  a directory given as input fails rather than lexing as an empty file" \
	  || { echo "FAIL: a directory as input gave: $$out (exit $$code)"; exit 1; }
	@out="$$($(BUILD)/bin/scilex --example python - <$(BUILD) 2>&1)"; code=$$?; \
	 test $$code -eq 1 && printf '%s\n' "$$out" | grep -q 'cannot read input' \
	  && echo "  a directory on standard input fails rather than lexing as an empty file" \
	  || { echo "FAIL: a directory on stdin gave: $$out (exit $$code)"; exit 1; }
	@if [ -e /proc/self/mem ]; then \
	   out="$$($(BUILD)/bin/scilex --example python /proc/self/mem 2>&1)"; code=$$?; \
	   test $$code -eq 1 && printf '%s\n' "$$out" | grep -q 'cannot read input' \
	    && echo "  a file that opens and fails to read (/proc/self/mem) fails with status 1" \
	    || { echo "FAIL: reading /proc/self/mem gave: $$out (exit $$code)"; exit 1; }; \
	 fi
	@if [ -w /dev/full ]; then \
	   out="$$($(BUILD)/bin/scilex --example python 2>&1 >/dev/full)"; code=$$?; \
	   test $$code -eq 1 && printf '%s\n' "$$out" | grep -q 'cannot write the output' \
	    && echo "  an output that cannot be written (/dev/full) fails with status 1" \
	    || { echo "FAIL: writing to /dev/full gave: $$out (exit $$code)"; exit 1; }; \
	 fi
	@echo "examples: all self-checks pass"

# Deterministic lexer-oracle gate (fuzz/reference.hpp): runs every property invariant
# (munch equivalence vs an independent reference scanner, coverage, lazy==eager, layout
# balance, positioned errors, determinism) over the example grammars x a fixed adversarial
# input set, compiled -Werror. The continuous libFuzzer explorer is `make fuzz`.
# The python example grammars against CPython's tokenize over the interpreter's whole standard library
# (Python 3.12 or later; an earlier one skips): a file that lexes differently counts against a floor.
python-oracle: cli
	$(PYRUN) tests/oracle/python_tokenize.py $(BUILD)/bin/scilex

# The cpp grammar against Clang's raw lexer over the C++ standard library's headers (CLANG= names the compiler).
cpp-oracle: cli
	$(PYRUN) tests/oracle/cpp_clang.py $(BUILD)/bin/scilex

# The xml grammar against expat over the XML files of the running interpreter's test suite.
xml-oracle: cli
	$(PYRUN) tests/oracle/xml_expat.py $(BUILD)/bin/scilex

# The oracles' own packages (tests/oracle/requirements.txt), with the documentation toolchain as the css
# corpus, in a venv of their own.
ORACLE_VENV ?= $(BUILD)/.venv-oracle
oracle-venv: $(ORACLE_VENV)/.installed
$(ORACLE_VENV)/.installed: tests/oracle/requirements.txt docs/requirements.txt
	@test -x $(ORACLE_VENV)/bin/python || python3 -m venv $(ORACLE_VENV)
	$(ORACLE_VENV)/bin/pip install -q -r tests/oracle/requirements.txt -r docs/requirements.txt
	@touch $@

# The css grammar against tinycss2 over the style sheets of that venv's interpreter and packages.
css-oracle: cli oracle-venv
	$(ORACLE_VENV)/bin/python tests/oracle/css_tinycss2.py $(BUILD)/bin/scilex

# The yaml grammar against PyYAML's scanner over that venv's YAML files and this repository's workflows.
yaml-oracle: cli oracle-venv
	$(ORACLE_VENV)/bin/python tests/oracle/yaml_pyyaml.py $(BUILD)/bin/scilex

# The julia grammar against the tokenizer of Julia's own parser, over Julia's standard library and tests.
# JULIA names the interpreter; where none is installed the check is skipped with a warning (CI runs it).
JULIA ?= julia
julia-oracle: cli
	@if command -v $(firstword $(JULIA)) >/dev/null 2>&1; then JULIA='$(JULIA)' $(PYRUN) tests/oracle/julia_juliasyntax.py $(BUILD)/bin/scilex; \
	 else echo "julia-oracle: WARN — no $(firstword $(JULIA)) here, skipped (CI runs it)"; fi

fuzz-check:
	@mkdir -p $(BUILD)/fuzz
	c++ $(CXXSTD) -O2 $(STRICT) $(INCLUDES) -Iexamples -Ifuzz fuzz/oracle_check.cpp -o $(BUILD)/fuzz/oracle_check
	@$(BUILD)/fuzz/oracle_check

# ThreadSanitizer: one const lexer shared by eight threads, every thread's first scan released at once on
# a barrier, over a DFA grammar, a modal one, one with layout and a hybrid one (tests/tsan/tsan_lexer.cpp).
# SCILEX_TSAN_INJECT_RACE=1 injects a race to show the harness can report one.
TSAN_CXX ?= clang++
tsan:
	@mkdir -p $(BUILD)
	$(TSAN_CXX) $(CXXSTD) -O1 -g -fsanitize=thread $(STRICT) $(INCLUDES) -Iexamples tests/tsan/tsan_lexer.cpp -o $(BUILD)/tsan_lexer
	@# TSan cannot map its shadow memory under the high-entropy ASLR of recent Linux kernels: run without it there.
	@if command -v setarch >/dev/null 2>&1; then setarch $$(uname -m) -R $(BUILD)/tsan_lexer; else $(BUILD)/tsan_lexer; fi

# Exhaustive lexer-oracle gate: scilex::lexer vs reference.hpp over every small rule-set (1..3 rules
# from a fixed non-nullable palette, order + skip significant) crossed with every input up to length
# EL_N (the shared Python enumerator, plus a multi-byte code point), under BOTH error policies. The
# generalisation of fuzz-check's fixed grammars. Deterministic; the default EL_N is the ~10 s PR tier.
EL_N ?= 6
exhaustive-lex:
	@mkdir -p $(BUILD)/fuzz
	@$(PYRUN) -c "from sciforge.corpus.exhaustive import enumerate_inputs as I; open('$(BUILD)/fuzz/el_inps.txt','w').write(chr(10).join(I($(EL_N))))"
	c++ $(CXXSTD) -O2 $(STRICT) $(INCLUDES) -Iexamples -Ifuzz fuzz/exhaustive_lex.cpp -o $(BUILD)/fuzz/exhaustive_lex
	@$(BUILD)/fuzz/exhaustive_lex $(BUILD)/fuzz/el_inps.txt

# Continuous, coverage-guided fuzzing carrying the property oracle (fuzz/reference.hpp):
# Clang + libFuzzer + ASan/UBSan. NOT part of the gate (it runs unbounded) — the bounded,
# deterministic gate is `make fuzz-check`. FUZZ_TIME bounds a local run; the corpus lives
# under build/ (not versioned), seeded from the example grammars and tests as representative
# byte sequences. A wrong tokenization aborts with the grammar and the violated invariant.
#
# FUZZ_LDFLAGS reaches the link. Measured on macOS arm64 with Homebrew clang 22 and Apple ld-1115:
# ld64 rejects the instrumented object ("invalid r_symbolnum"), and an lld-linked binary loses
# exception unwinding (the oracle's own catch is never reached); FUZZ_LDFLAGS=-Wl,-ld_classic links
# a binary whose exceptions work.
FUZZ_TIME    ?= 30
# 2 KiB is past every stretch that arms a DFA walk memo (32 bytes) many times over; the scaling of long
# inputs is fuzz-check's (its 64 KiB cases), where it costs one run rather than every execution.
FUZZ_MAX_LEN ?= 2048
FUZZ_LDFLAGS ?=
# The fuzzer build needs a clang with libFuzzer; a versioned one is named here (CI: clang++-18).
FUZZ_CLANG   ?= clang++
fuzz:
	@mkdir -p $(BUILD)/fuzz/corpus
	@cp examples/*.hpp tests/*.cpp $(BUILD)/fuzz/corpus/ 2>/dev/null || true
	$(FUZZ_CLANG) $(CXXSTD) -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined $(INCLUDES) -Iexamples -Ifuzz fuzz/fuzz_lexer.cpp $(FUZZ_LDFLAGS) -o $(BUILD)/fuzz/fuzz_lexer
	$(BUILD)/fuzz/fuzz_lexer -max_total_time=$(FUZZ_TIME) -timeout=10 -max_len=$(FUZZ_MAX_LEN) \
	    -artifact_prefix=$(BUILD)/fuzz/ $(BUILD)/fuzz/corpus

# The release tier's long fuzzing, fuzz-long.yml's run: the property oracle over 100 000 random grammars from a fresh
# seed (printed, SEED= replays it), then libFuzzer for FUZZ_LONG_TIME seconds on the kept corpus.
fuzz-long: fuzz-check
	$(BUILD)/fuzz/oracle_check $(or $(SEED),$(shell date +%s)) $(or $(ITERATIONS),100000)
	$(MAKE) --no-print-directory fuzz FUZZ_TIME=$(or $(FUZZ_LONG_TIME),1800)

# Version-consistency gate: pyproject.toml is the single source of truth — `make
# release` bumps __init__.py from it, CMakeLists.txt derives it. Asserts the three
# agree and that CMake still DERIVES (no hardcoded literal that could drift) — the
# invariant the CMake 2026.6.1-vs-.3 drift violated.
version-check:
	@py=$$(sed -nE 's/^version = "([0-9][0-9.]*)"/\1/p' pyproject.toml); \
	 ini=$$(sed -nE 's/^__version__ = "([0-9][0-9.]*)"/\1/p' python/scilex/__init__.py); \
	 if [ -z "$$py" ]; then echo "version-check: no version found in pyproject.toml"; exit 1; fi; \
	 if [ "$$py" != "$$ini" ]; then echo "version-check: DRIFT pyproject=$$py vs __init__=$$ini"; exit 1; fi; \
	 hpp=$$(sed -nE 's/^#define SCILEX_VERSION_(MAJOR|MINOR|PATCH) ([0-9]+)$$/\2/p' include/scilex/version.hpp | paste -sd. -); \
	 if [ "$$py" != "$$hpp" ]; then echo "version-check: DRIFT pyproject=$$py vs include/scilex/version.hpp=$$hpp"; exit 1; fi; \
	 if ! grep -q 'file(READ.*pyproject\.toml' CMakeLists.txt; then echo "version-check: CMakeLists.txt must derive its version from pyproject.toml"; exit 1; fi; \
	 if grep -qE '^project\([A-Za-z_]+ VERSION [0-9]' CMakeLists.txt; then echo "version-check: CMakeLists.txt has a hardcoded VERSION (must derive from pyproject.toml)"; exit 1; fi; \
	 doc=$$(sed -nE 's|.*github.com/RECHE23/scilex GIT_TAG v([0-9][0-9.]*[0-9]).*|\1|p' docs/site/getting-started.md); \
	 if [ "$$py" != "$$doc" ]; then echo "version-check: DRIFT pyproject=$$py vs docs/site/getting-started.md's GIT_TAG v$$doc"; exit 1; fi; \
	 real=$$(sed -nE 's/^set\(SCILEX_REAL_TAG "(v[0-9][0-9.]*)".*/\1/p' CMakeLists.txt); \
	 readme=$$(sed -nE 's/.*-DSCILEX_REAL_TAG=(v[0-9][0-9.]*[0-9]).*/\1/p' README.md); \
	 if [ "$$real" != "$$readme" ]; then echo "version-check: DRIFT CMakeLists.txt's SCILEX_REAL_TAG=$$real vs README.md's $$readme"; exit 1; fi; \
	 floor=$$(sed -nE 's/.*real-regex>=([0-9][0-9.]*).*/v\1/p' pyproject.toml | head -1); \
	 if [ "$$real" != "$$floor" ]; then echo "version-check: DRIFT CMakeLists.txt's SCILEX_REAL_TAG=$$real vs pyproject.toml's $$floor"; exit 1; fi; \
	 echo "version-check: $$py (pyproject = __init__ = version.hpp = CMake-derived = getting-started's tag; README's REAL tag $$real)"

# The complete local quality gate in one command — the canonical pre-push check
# and, since CI no longer runs macOS (see .github/workflows/ci.yml), the macOS gate
# of record. Runs every check this machine owns and fails on any issue, including a
# lint warning or any coverage dimension below 100%. If an incremental coverage build
# is ever suspect, `rm -rf $(COV_DIR)` first to force a clean re-measure.
# Pin-drift lint: fail if this repo's workflows pin more than one SciForge version (the shared
# tools/check-pins.sh, owned by SciForge). Skipped with a warning when the sibling tool is absent.
check-pins:
	@if test -x $(SCIFORGE_TOOLS)/check-pins.sh; then $(SCIFORGE_TOOLS)/check-pins.sh .; \
	 else echo "check-pins: WARN — $(SCIFORGE_TOOLS)/check-pins.sh absent, skipped (CI covers it)"; fi
	@python3 tools/check_real_pins.py --self-test && python3 tools/check_real_pins.py

# Fail-fast: cheap/fast first (format, version, pins, doc), expensive last (sanitize, coverage).
# The steps of the verification tiers (make/quality.mk, below) that take arguments or wrap a tool, as targets of their own.
# lint's own status counts too: piped into tee it was lost, and a missing clang-tidy ("No such file or directory",
# no warning: in the log) passed the gate having linted nothing.
lint-gate:
	@mkdir -p $(BUILD); $(MAKE) --no-print-directory lint > $(BUILD)/lint.log 2>&1; status=$$?; cat $(BUILD)/lint.log; \
	  [ $$status -eq 0 ] || { echo "lint-gate: FAIL, lint exited $$status (see $(BUILD)/lint.log)"; exit 1; }; \
	  ! grep -qE 'warning:|error:' $(BUILD)/lint.log || { echo "lint-gate: FAIL (see $(BUILD)/lint.log)"; exit 1; }

stubtest-gate:
	@if $(MYPY_PYTHON) -c 'import mypy' >/dev/null 2>&1; then $(MAKE) --no-print-directory python-stubtest; \
	 else echo "stubtest-gate: WARN — mypy absent from MYPY_PYTHON, python-stubtest skipped (CI runs it)"; fi

test-gcc:
	@if command -v g++-14 >/dev/null 2>&1; then $(MAKE) --no-print-directory test CXX=g++-14 BUILD=$(BUILD)/gcc; \
	 else echo "test-gcc: WARN — g++-14 absent, GCC leg skipped"; fi

full-local-gate:
	@$(MAKE) --no-print-directory check-push

# doc-check builds the docs under the EXACT CI Doxygen (1.9.8, in Docker) via the shared SciForge tool,
# so a warning the developer's newer local Doxygen tolerates cannot slip past to CI or a release (the
# gate-hole that shipped a broken Docs build with v2026.7.0's release candidate). Skipped with a warning
# when Docker or the tool is absent — visible, never a false green; the Docs CI job is the backstop.
doc-check:
	@if command -v docker >/dev/null 2>&1 && test -x $(SCIFORGE_TOOLS)/doxygen-check.sh; then \
	   $(SCIFORGE_TOOLS)/doxygen-check.sh . Doxyfile; \
	 else \
	   echo "doc-check: WARN — Docker or $(SCIFORGE_TOOLS)/doxygen-check.sh absent, CI-Doxygen check skipped (the Docs CI job is the backstop)"; \
	 fi

format-check:
	uncrustify -c $(SCIFORGE_LINT)/uncrustify.cfg --check $(FORMAT_FILES)

install:
	$(PYTHON) -m pip install .

# Local downstream-consumer smoke: install REAL then SciLex to a throwaway prefix, then build the
# existing cmake/smoke project purely through find_package(scilex CONFIG) — proving the installed config
# package and its transitive real:: dependency resolve from one prefix. Mirrors REAL's install-smoke;
# reuses the cmake/smoke fixture CI already drives, so nothing new is invented.
install-smoke:
	@set -e; \
	 pfx=$$(mktemp -d); cfg=$$(mktemp -d); work=$$(mktemp -d); \
	 trap 'rm -rf "$$pfx" "$$cfg" "$$work"' EXIT; \
	 real_src=$$(cd $$(dirname $(REAL_INCLUDE)) && pwd); \
	 echo "install-smoke: install REAL ($$real_src) + SciLex -> $$pfx, consume via find_package(scilex)"; \
	 $(CMAKE) -S "$$real_src" -B "$$cfg/real" -DCMAKE_INSTALL_PREFIX="$$pfx" -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_TESTING=OFF >/dev/null; \
	 $(CMAKE) --install "$$cfg/real" >/dev/null; \
	 $(CMAKE) -S . -B "$$cfg/scilex" $(CMAKE_REAL) -DCMAKE_INSTALL_PREFIX="$$pfx" -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_TESTING=OFF >/dev/null; \
	 $(CMAKE) --install "$$cfg/scilex" >/dev/null; \
	 echo "  find_package(scilex CONFIG REQUIRED) -> scilex::scilex + transitive real::real"; \
	 $(CMAKE) -S cmake/smoke -B "$$work/b" -DCMAKE_PREFIX_PATH="$$pfx" >/dev/null; \
	 $(CMAKE) --build "$$work/b" >/dev/null; \
	 (cd "$$work/b" && $(CTEST) --output-on-failure); \
	 verfile="$$pfx/lib/cmake/real/realConfigVersion.cmake"; \
	 real_ver=$$(sed -nE 's/^set\(PACKAGE_VERSION "([^"]*)"\)/\1/p' "$$verfile"); \
	 floor=$$(sed -nE 's/^set\(SCILEX_REAL_TAG "v([0-9][0-9.]*)".*/\1/p' CMakeLists.txt); \
	 next_year="$$(( $${floor%%.*} + 1 )).1.0"; \
	 cp "$$verfile" "$$verfile.orig"; \
	 sed "s/\"$$real_ver\"/\"2026.10.18\"/g" "$$verfile.orig" > "$$verfile"; \
	 if out=$$($(CMAKE) -S cmake/smoke -B "$$work/old-real" -DCMAKE_PREFIX_PATH="$$pfx" 2>&1); then \
	   echo "install-smoke: FAIL — find_package(scilex) accepted an older REAL (2026.10.18) at configure time"; exit 1; \
	 else \
	   printf '%s\n' "$$out" | grep -qF '2026.10.18' && printf '%s\n' "$$out" | grep -qF "$$floor" \
	     || { printf '%s\n' "$$out"; echo "install-smoke: FAIL — refusal did not name both 2026.10.18 and $$floor"; exit 1; }; \
	 fi; \
	 if out=$$($(CMAKE) -S cmake/smoke -B "$$work/old-real-cached" -Dreal_VERSION="$$next_year" -DCMAKE_PREFIX_PATH="$$pfx" 2>&1); then \
	   echo "install-smoke: FAIL — find_package(scilex) accepted an older REAL (2026.10.18) with -Dreal_VERSION=$$next_year"; exit 1; \
	 else \
	   printf '%s\n' "$$out" | grep -qF '2026.10.18' && printf '%s\n' "$$out" | grep -qF "$$floor" \
	     || { printf '%s\n' "$$out"; echo "install-smoke: FAIL — cached-var refusal did not name both 2026.10.18 and $$floor"; exit 1; }; \
	 fi; \
	 sed "s/\"$$real_ver\"/\"$$next_year\"/g" "$$verfile.orig" > "$$verfile"; \
	 if ! $(CMAKE) -S cmake/smoke -B "$$work/next-year-real" -DCMAKE_PREFIX_PATH="$$pfx" >/dev/null 2>&1; then \
	   echo "install-smoke: FAIL — find_package(scilex) refused a next-year REAL ($$next_year) at configure time"; exit 1; \
	 fi; \
	 rm -rf "$$pfx/lib/cmake/real"; \
	 mkdir -p "$$work/fc-src"; \
	 cp cmake/smoke/main.cpp "$$work/fc-src/main.cpp"; \
	 printf '%s\n' \
	   'cmake_minimum_required(VERSION 3.24)' \
	   'project(scilex_fc_smoke LANGUAGES CXX)' \
	   'include(FetchContent)' \
	   'set(BUILD_TESTING OFF CACHE BOOL "" FORCE)' \
	   'FetchContent_Declare(real SOURCE_DIR "$${REAL_SRC}" OVERRIDE_FIND_PACKAGE)' \
	   'find_package(scilex CONFIG REQUIRED)' \
	   'add_executable(smoke main.cpp)' \
	   'target_link_libraries(smoke PRIVATE scilex::scilex)' \
	   'set_target_properties(smoke PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)' \
	   'enable_testing()' \
	   'add_test(NAME smoke COMMAND smoke)' \
	   > "$$work/fc-src/CMakeLists.txt"; \
	 if ! out=$$($(CMAKE) -S "$$work/fc-src" -B "$$work/fc-build" -DREAL_SRC="$$real_src" -DCMAKE_PREFIX_PATH="$$pfx" 2>&1); then \
	   printf '%s\n' "$$out"; \
	   echo "install-smoke: FAIL — find_package(scilex) refused FetchContent OVERRIDE_FIND_PACKAGE REAL"; exit 1; \
	 fi; \
	 $(CMAKE) --build "$$work/fc-build" >/dev/null; \
	 (cd "$$work/fc-build" && $(CTEST) --output-on-failure); \
	 if ! out=$$($(CMAKE) -S "$$work/fc-src" -B "$$work/fc-cached-build" -DREAL_SRC="$$real_src" -Dreal_VERSION="v$$next_year" -DCMAKE_PREFIX_PATH="$$pfx" 2>&1); then \
	   printf '%s\n' "$$out"; \
	   echo "install-smoke: FAIL — find_package(scilex) refused FetchContent REAL with cached -Dreal_VERSION=v$$next_year"; exit 1; \
	 fi; \
	 $(CMAKE) --build "$$work/fc-cached-build" >/dev/null; \
	 (cd "$$work/fc-cached-build" && $(CTEST) --output-on-failure); \
	 echo "install-smoke: OK (find_package(scilex) + transitive real::real; 2026.10.18 refused with/without cached real_VERSION, $$real_ver, $$next_year and FetchContent REAL accepted)"

uninstall:
	$(PYTHON) -m pip uninstall -y scilex

# Install the scilex CLI binary — opt-in and separate from the pip package, so a
# plain `make install` never needs write access to a system prefix. Override the
# location with PREFIX= or BINDIR=; DESTDIR is honoured for staged installs.
install-cli: cli
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 $(BUILD)/bin/scilex $(DESTDIR)$(BINDIR)/scilex
	@echo "installed: $(DESTDIR)$(BINDIR)/scilex (override location with PREFIX= or BINDIR=)"

uninstall-cli:
	rm -f $(DESTDIR)$(BINDIR)/scilex

# Cuts a calendar-versioned release: computes YYYY.M.PATCH with the patch reset
# each month (first release of a month is .0; PEP 440 drops leading zeros, so
# 2026.6.1, never 2026.06.001), bumps pyproject.toml + __init__.py (CMakeLists.txt
# derives its version from pyproject.toml, so it follows automatically), commits, tags and
# pushes from a clean main. Pushing the tag IS the release. PyPI publishing is a
# separate, per-package opt-in (add a release.yml workflow + a PyPI Trusted
# Publisher); without it, this just creates a versioned git tag.
# One-shot release. Auto-computes the CalVer version, rolls the CHANGELOG's Unreleased section into it,
# stamps an ANNOTATED tag from that section (--cleanup=verbatim: by default git drops its "## " headings
# as comments, and the tag becomes the GitHub release notes), and pushes. DRY_RUN=1 runs the whole computation and the two
# guards (empty-Unreleased FAIL, stale-bench WARN) with no commit/tag/push — the only way to audit a
# one-shot that publishes. Portable awk/sed (BSD + GNU); never runs itself from a test (that would push).
# The version `make release` (SciForge's make/release.mk, below) writes: pyproject.toml, __init__.py, version.hpp.
release-bump:
	@test -n "$(VERSION)" || { echo "release-bump: VERSION= is required"; exit 1; }
	@sed -i.bak -E "s/^version = \".*\"/version = \"$(VERSION)\"/" pyproject.toml && rm -f pyproject.toml.bak
	@sed -i.bak -E "s/^__version__ = \".*\"/__version__ = \"$(VERSION)\"/" python/scilex/__init__.py && rm -f python/scilex/__init__.py.bak
	@version="$(VERSION)"; maj=$${version%%.*}; rest=$${version#*.}; min=$${rest%%.*}; pat=$${rest#*.}; \
	 sed -i.bak -E -e "s/^#define SCILEX_VERSION_MAJOR [0-9]+$$/#define SCILEX_VERSION_MAJOR $$maj/" \
	   -e "s/^#define SCILEX_VERSION_MINOR [0-9]+$$/#define SCILEX_VERSION_MINOR $$min/" \
	   -e "s/^#define SCILEX_VERSION_PATCH [0-9]+$$/#define SCILEX_VERSION_PATCH $$pat/" include/scilex/version.hpp \
	   && rm -f include/scilex/version.hpp.bak
	@sed -i.bak -E "s|(github.com/RECHE23/scilex GIT_TAG )v[0-9][0-9.]*|\1v$(VERSION)|" docs/site/getting-started.md \
	   && rm -f docs/site/getting-started.md.bak
	@real=$$(sed -nE 's/^set\(SCILEX_REAL_TAG "(v[0-9][0-9.]*)".*/\1/p' CMakeLists.txt); \
	 sed -i.bak -E "s/(-DSCILEX_REAL_TAG=)v[0-9][0-9.]*[0-9]/\1$$real/" README.md && rm -f README.md.bak

# Advisory at release (it warns, never blocks): BENCHMARKS.md stamped against the real-regex the floor pins.
bench-stamp-check:
	@stamped=$$(grep -oE 'real-regex [0-9]+\.[0-9]+\.[0-9]+' BENCHMARKS.md | head -1 | awk '{print $$2}'); \
	 pinned=$$(sed -nE 's/.*real-regex>=([0-9.]+).*/\1/p' pyproject.toml | head -1); \
	 if [ -n "$$stamped" ] && [ "$$stamped" != "$$pinned" ]; then \
	   echo "bench-stamp-check: BENCHMARKS.md stamped against real-regex $$stamped, pyproject pins >= $$pinned; benchmarks may be stale (re-run 'make bench-lex', or proceed knowingly)"; exit 1; fi

clean:
	rm -rf $(BUILD)

# The verification tiers and the calendar release every SciForge project shares (the sibling checkout's make/).
# Optional, so a checkout without the sibling (CI pins its own SciForge) still runs every other target.
SCIFORGE_MAKE    ?= ../sciforge/make
QUALITY_COMMIT   := format-check version-check check-pins symbol-hygiene headers-alone core-check coverage-gate
QUALITY_PUSH     := actionlint doc-no-coverage doc-check docs-site-gate misra test install-smoke example python-oracle cpp-oracle xml-oracle \
                    css-oracle yaml-oracle julia-oracle fuzz-check exhaustive-lex python-test check-sabotage stubtest-gate \
                    lint-gate test-gcc sanitize tsan
QUALITY_RELEASE  := fuzz-long
RELEASE_FILES    := pyproject.toml python/scilex/__init__.py include/scilex/version.hpp docs/site/getting-started.md README.md
# ci.yml's paths-ignore: a HEAD changed in those paths alone is judged by ci.yml's run before it.
RELEASE_CI_IGNORED := *.md docs/*
RELEASE_ADVISORY := bench-stamp-check
-include $(SCIFORGE_MAKE)/quality.mk
-include $(SCIFORGE_MAKE)/release.mk
