# Threads

A lexer is immutable once built: its DFAs are built in the constructor, and every `tokenize` call and
every `scan` range keeps its own mode stack and walk memos. One `const` lexer can therefore be shared by
any number of threads, each lexing its own text. `make tsan` checks this under ThreadSanitizer, locally
and in CI: eight threads share each fresh lexer and start at once, over four grammars — one entirely on
its DFA, a modal one, one with layout, and a hybrid one with rules on the per-rule path — and every
thread's tokens must equal the single-threaded ones.

An iterator from `scan` and a stream from `stream()` are cursors: drive each from one thread.

In Python, `tokenize` and a stream's `feed` and `finish` release the GIL around inputs of 4 KiB and
more, so threads lexing large inputs run in parallel; `scan` holds the GIL for each one-token step. A
second thread that calls `feed` or `finish` on a stream already being fed gets a `RuntimeError` instead
of racing on its buffer.

The rules left on the per-rule path call `real::regex`. Up to REAL 2026.9.7 its lazy-DFA caches were
shared by all threads behind one lock per regex, so threads scanning with such a rule queued on it.
From REAL 2026.9.8, which SciLex requires, each thread leases its own caches from the regex's pool and
takes no lock.
