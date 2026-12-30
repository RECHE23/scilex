// SciLex — Python extension module (CPython Limited API, abi3).
//
// Exposes the generic maximal-munch lexer:
//   _scilex.compile(rules) -> capsule        # [(kind, pattern, skip[, in_mode[, action[, after[, not_after]]]]), …]
//   _scilex.tokenize(handle, text, eof) -> list  # [(kind, lexeme, offset, line, column, mode), …]
//   _scilex.scan_start(handle, text, eof) -> capsule  # a lazy scan cursor
//   _scilex.scan_next(cursor) -> tuple | None    # the next 6-token tuple, or None at the end
//   _scilex.stream_start(handle) -> capsule       # text fed in pieces (scilex::token_stream)
//   _scilex.stream_feed(stream, chunk) -> list     # the tokens no text still to come can change
//   _scilex.stream_finish(stream) -> list          # the tokens left once the text has ended
//   _scilex.layout(tokens, insignificant=(), source=None, tabs='columns', entry_kinds=(), value_kinds=()) -> list
//   _scilex.error                             # raised on a bad pattern, unlexable input, or bad indent
//
// A compiled lexer (held in a PyCapsule) owns its REAL regexes, so the rules are
// compiled once and reused. Tokenization runs on UTF-8 bytes — SciLex's model —
// so offset/column are byte indices (0- and 1-based) and lexemes are decoded
// back to str. On an unlexable position the raised error carries .offset/.line/
// .column (the byte position); the Python wrapper surfaces these as .position.
// When `eof` is true a terminal end_of_input token is appended/yielded.

#define PY_SSIZE_T_CLEAN
#define Py_LIMITED_API 0x030B0000
#include <Python.h>

#include <scilex/grammar.hpp>
#include <scilex/scilex.hpp>
#include <scilex/layout.hpp> // opt-in: not pulled in by scilex.hpp
#include <sciforge/binding/convert.hpp>
#include <sciforge/binding/dispatch.hpp>
#include <sciforge/binding/error.hpp>
#include <sciforge/binding/gil.hpp>
#include <sciforge/binding/module.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <exception>
#include <map>
#include <optional>
#include <stdexcept>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The module error type (scilex.error) is created by SCIFORGE_MODULE at the bottom and
// reached through this fixed-name getter; the helpers below build positioned errors on it.
SCIFORGE_BINDING_ERROR_GETTER;

namespace {

namespace sb = sciforge::binding;

// The class of scilex._errors named `name`: a scilex.error and the built-in `builtin` (norm Q6). The built-in itself when
// that module cannot be read (the extension imported alone). Holds a reference for the full expression that names it:
// PyErr_SetString(library_type {"ValueError", PyExc_ValueError}, message).
class library_type
{
public:
    library_type(const char* name, PyObject* builtin)
    {
        PyErr_Clear(); // a pending error is about to be replaced; the import must not run under it
        PyObject* errors = PyImport_ImportModule("scilex._errors"); // already imported: a dictionary lookup
        type_            = errors != nullptr ? PyObject_GetAttrString(errors, name) : nullptr;
        Py_XDECREF(errors);
        if (type_ == nullptr || PyObject_IsSubclass(type_, builtin) != 1
            || PyObject_IsSubclass(type_, sciforge_module_error()) != 1) {
            PyErr_Clear();
            Py_XDECREF(type_);
            Py_INCREF(builtin);
            type_ = builtin;
        }
    }
    library_type(const library_type&)            = delete;
    library_type& operator=(const library_type&) = delete;
    ~library_type() { Py_DECREF(type_); }
    operator PyObject*() const { return type_; } // NOLINT(google-explicit-constructor): it stands for the type

private:
    PyObject* type_ {nullptr};
};

// Bridge the in-flight C++ exception to a Python error: a refused argument (std::invalid_argument, scilex::argument_error)
// -> scilex._errors.ValueError, a call out of order (scilex::state_error) -> scilex._errors.RuntimeError, and through the
// shared substrate bad_alloc -> MemoryError, any other std::exception -> scilex.error, else internal error.
PyObject* set_cpp_error()
{
    try {
        throw;
    }
    catch (const std::invalid_argument& error) {
        PyErr_SetString(library_type {"ValueError", PyExc_ValueError}, error.what());
    }
    catch (const scilex::state_error& error) {
        PyErr_SetString(library_type {"RuntimeError", PyExc_RuntimeError}, error.what());
    }
    catch (...) {
        return sb::set_cpp_error(sciforge_module_error());
    }
    return nullptr;
}

constexpr const char* CAPSULE_NAME        = "scilex.lexer";
constexpr const char* SCAN_CAPSULE_NAME   = "scilex.scan";
constexpr const char* STREAM_CAPSULE_NAME = "scilex.stream";

// The subclass of scilex.error named `subclass` (LexError, LayoutError), defined by the scilex
// package; scilex.error itself when the package has not defined it (the extension imported alone).
PyObject* error_subclass(const char* subclass)
{
    PyObject* package = PyImport_ImportModule("scilex"); // already imported: a dictionary lookup
    PyObject* type    = package != nullptr ? PyObject_GetAttrString(package, subclass) : nullptr;
    Py_XDECREF(package);
    if (type == nullptr || PyObject_IsSubclass(type, sciforge_module_error()) != 1) {
        PyErr_Clear();
        Py_XDECREF(type);
        Py_INCREF(sciforge_module_error());
        return sciforge_module_error();
    }
    return type;
}

// Raises scilex.<subclass> (a subclass of scilex.error) carrying the byte position of the offending
// input, as the instance attributes .offset/.line/.column (the wrapper turns them into .position).
void set_positioned_error(const char* message, scilex::position where, const char* subclass,
                          PyObject* tokens = nullptr)
{
    PyObject* type = error_subclass(subclass);
    PyObject* exc  = PyObject_CallFunction(type, "s", message);
    if (exc == nullptr) {
        PyErr_SetString(type, message); // fallback: message only, no position
        Py_DECREF(type);
        return;
    }
    PyObject* offset = PyLong_FromSsize_t(static_cast<Py_ssize_t>(where.offset));
    PyObject* line   = PyLong_FromSsize_t(static_cast<Py_ssize_t>(where.line));
    PyObject* column = PyLong_FromSsize_t(static_cast<Py_ssize_t>(where.column));
    if (offset != nullptr && line != nullptr && column != nullptr) {
        PyObject_SetAttrString(exc, "offset", offset);
        PyObject_SetAttrString(exc, "line", line);
        PyObject_SetAttrString(exc, "column", column);
    }
    if (tokens != nullptr) {
        PyObject_SetAttrString(exc, "tokens", tokens); // a stream's: the tokens its call decided before the error
    }
    Py_XDECREF(offset);
    Py_XDECREF(line);
    Py_XDECREF(column);
    PyErr_SetObject(type, exc);
    Py_DECREF(exc);
    Py_DECREF(type);
}

// RAII GIL release (restores on every exit, including a throw): the shared
// sciforge::binding::gil_release, kept under the local name the call site uses.
using GilRelease = sciforge::binding::gil_release;

// Releasing the GIL costs a thread-state save/restore (plus re-acquire contention)
// that only pays off once the pure-C++ scan outlasts it. tokenize then builds
// O(tokens) Python objects under the GIL — the same serial-tail shape as REAL's
// findall — so it reuses REAL's measured 4 KB collect threshold (see BENCHMARKS.md):
// below it the toggle would dwarf a sub-millisecond call and regress multithreading.
constexpr Py_ssize_t gil_release_collect_min_bytes = 4096;

// Borrows the source bytes of a str or bytes object WITHOUT copying: for bytes, its
// buffer; for str, its cached UTF-8 (SciLex lexes UTF-8, so offsets stay byte
// indices). The buffer stays valid while `obj` is alive — both types are immutable,
// so it is stable even with the GIL released. `is_bytes` records the input type so
// the output lexemes can match it. Returns 0 on success, -1 (TypeError set) otherwise.
int read_source(PyObject* obj, const char** data, Py_ssize_t* len, bool* is_bytes)
{
    if (PyBytes_Check(obj)) {
        char*      buffer = nullptr;
        Py_ssize_t size   = 0;
        if (PyBytes_AsStringAndSize(obj, &buffer, &size) < 0) {
            return -1;
        }
        *data     = buffer;
        *len      = size;
        *is_bytes = true;
        return 0;
    }
    if (PyUnicode_Check(obj)) {
        Py_ssize_t  size   = 0;
        const char* buffer = PyUnicode_AsUTF8AndSize(obj, &size);
        if (buffer == nullptr) {
            return -1;
        }
        *data     = buffer;
        *len      = size;
        *is_bytes = false;
        return 0;
    }
    PyErr_SetString(library_type {"TypeError", PyExc_TypeError}, "expected str or bytes");
    return -1;
}

// ---------- C-native Token / Position (the bulk-tokenization diet) ----------
// A token is built ONCE, as a C heap type, instead of a C tuple that Python then re-wraps. The API is
// identical (attributes, __eq__/__hash__/__repr__, and the manual constructors still work).

// A minimal owning PyObject reference — used only under the GIL. Move transfers ownership; copy INCREFs,
// so a wrapped C++ Token stays value-correct through class_wrap's move-construct and any Python-level
// copy of the instance.
struct py_ref {
    PyObject* p {nullptr};

    py_ref() = default;
    static py_ref steal(PyObject* newref) noexcept { py_ref r; r.p = newref; return r; }
    static py_ref borrow(PyObject* obj) noexcept { py_ref r; r.p = obj; Py_XINCREF(obj); return r; }
    py_ref(const py_ref& o) noexcept : p(o.p) { Py_XINCREF(p); }
    py_ref(py_ref&& o) noexcept : p(o.p) { o.p = nullptr; }
    py_ref& operator=(const py_ref& o) noexcept
    {
        PyObject* q = o.p;
        Py_XINCREF(q);
        Py_XDECREF(p);
        p = q;
        return *this;
    }
    py_ref& operator=(py_ref&& o) noexcept
    {
        if (this != &o) {
            Py_XDECREF(p);
            p   = o.p;
            o.p = nullptr;
        }
        return *this;
    }
    ~py_ref() { Py_XDECREF(p); }
    [[nodiscard]] PyObject* get() const noexcept { return p; }
};

struct Position {
    long long offset {};
    long long line {};
    long long column {};
};

Position    make_position(long long offset, long long line, long long column)
{
    return Position {offset, line, column};
}
long long   position_offset(const Position& p) { return p.offset; }
long long   position_line(const Position& p) { return p.line; }
long long   position_column(const Position& p) { return p.column; }
std::string position_repr(const Position& p)
{
    // Matches the former Python Position.__repr__ order exactly: line, column, offset.
    return "Position(line=" + std::to_string(p.line) + ", column=" + std::to_string(p.column)
           + ", offset=" + std::to_string(p.offset) + ")";
}
bool        position_eq(const Position& a, const Position& b)
{
    return a.offset == b.offset && a.line == b.line && a.column == b.column;
}
std::size_t position_hash(const Position& p)
{
    std::size_t h = 0x345678U;
    h = (h ^ static_cast<std::size_t>(p.offset)) * 1000003U;
    h = (h ^ static_cast<std::size_t>(p.line)) * 1000003U;
    h = (h ^ static_cast<std::size_t>(p.column)) * 1000003U;
    return h;
}

struct Token {
    int    kind {};
    py_ref lexeme;   // str/bytes
    py_ref position; // a Position instance
    py_ref mode;     // str
};

// The manual constructor Token(kind, lexeme, position, mode="default"): borrow the object args (INCREF
// into the held py_refs) and intern the mode string. Mirrors the former Python Token.__init__. The lexeme
// must be str or bytes and the position a Position, so that repr, == and hash cannot fail later.
Token       make_token(int kind, PyObject* lexeme, PyObject* position, std::string mode)
{
    if (PyUnicode_Check(lexeme) == 0 && PyBytes_Check(lexeme) == 0) {
        throw sb::cast_error("Token lexeme must be str or bytes");
    }
    static_cast<void>(sb::class_unwrap<Position>(position)); // a TypeError for anything else
    return Token {kind, py_ref::borrow(lexeme), py_ref::borrow(position),
                  py_ref::steal(PyUnicode_FromStringAndSize(mode.data(),
                                                            static_cast<Py_ssize_t>(mode.size())))};
}
long long   token_kind(const Token& t) { return t.kind; }
PyObject*   token_lexeme(const Token& t) { return Py_NewRef(t.lexeme.get()); }
PyObject*   token_position(const Token& t) { return Py_NewRef(t.position.get()); }
PyObject*   token_mode(const Token& t) { return Py_NewRef(t.mode.get()); }
// The offset/line/column shortcuts delegate to position (like the former Token.offset property),
// returning the position's own attribute — a new ref, straight through the getset protocol.
PyObject*   token_offset(const Token& t) { return PyObject_GetAttrString(t.position.get(), "offset"); }
PyObject*   token_line(const Token& t) { return PyObject_GetAttrString(t.position.get(), "line"); }
PyObject*   token_column(const Token& t) { return PyObject_GetAttrString(t.position.get(), "column"); }
std::string token_repr(const Token& t)
{
    py_ref line {py_ref::steal(PyObject_GetAttrString(t.position.get(), "line"))};
    py_ref col {py_ref::steal(PyObject_GetAttrString(t.position.get(), "column"))};
    py_ref s {py_ref::steal(PyUnicode_FromFormat("Token(kind=%d, lexeme=%R, line=%S, column=%S, mode=%R)",
                                                 t.kind, t.lexeme.get(), line.get(), col.get(),
                                                 t.mode.get()))};
    if (s.get() == nullptr) {
        throw std::runtime_error("Token repr failed");
    }
    Py_ssize_t  size {0};
    const char* utf8 {PyUnicode_AsUTF8AndSize(s.get(), &size)};
    if (utf8 == nullptr) {
        throw std::runtime_error("Token repr encode failed");
    }
    return std::string(utf8, static_cast<std::size_t>(size));
}
bool        token_eq(const Token& a, const Token& b)
{
    if (a.kind != b.kind) {
        return false;
    }
    const int rl {PyObject_RichCompareBool(a.lexeme.get(), b.lexeme.get(), Py_EQ)};
    const int rp {PyObject_RichCompareBool(a.position.get(), b.position.get(), Py_EQ)};
    const int rm {PyObject_RichCompareBool(a.mode.get(), b.mode.get(), Py_EQ)};
    if (rl < 0 || rp < 0 || rm < 0) {
        throw std::runtime_error("Token comparison failed");
    }
    return rl != 0 && rp != 0 && rm != 0;
}
std::size_t token_hash(const Token& t)
{
    const Py_hash_t hl {PyObject_Hash(t.lexeme.get())};
    const Py_hash_t hp {PyObject_Hash(t.position.get())};
    const Py_hash_t hm {PyObject_Hash(t.mode.get())};
    if (hl == -1 || hp == -1 || hm == -1) {
        throw std::runtime_error("Token hash failed");
    }
    std::size_t h = 0x9E3779B9U;
    h = (h ^ static_cast<std::size_t>(t.kind)) * 1000003U;
    h = (h ^ static_cast<std::size_t>(hl)) * 1000003U;
    h = (h ^ static_cast<std::size_t>(hp)) * 1000003U;
    h = (h ^ static_cast<std::size_t>(hm)) * 1000003U;
    return h;
}

// Builds the (kind, lexeme, offset, line, column, mode) tuple for one token. The
// lexeme is a str (decoded from the UTF-8 bytes) when the source was str, or bytes
// when it was bytes — matching the input type. `mode` is the name of the mode the
// token was lexed in. Returns a new reference, or null on error.
// Builds a C-native Token for one token: a Position, the lexeme (a str decoded from UTF-8 when the
// source was str, or bytes when it was bytes), and the mode string (already interned — passed borrowed,
// INCREF'd into the Token). A synthetic token (newline/indent/dedent) carries a null-data view; "" makes
// an empty lexeme rather than tripping on null. Returns a new reference, or null on error.
PyObject* build_token_object(const scilex::token& token, bool is_bytes, PyObject* mode)
{
    const char*      data   = token.lexeme.data() != nullptr ? token.lexeme.data() : "";
    const Py_ssize_t size   = static_cast<Py_ssize_t>(token.lexeme.size());
    PyObject*        lexeme = is_bytes ? PyBytes_FromStringAndSize(data, size)
                                       : PyUnicode_FromStringAndSize(data, size);
    if (lexeme == nullptr) {
        return nullptr;
    }
    PyObject* position = sb::class_wrap<Position>(
        Position {static_cast<long long>(token.start.offset), static_cast<long long>(token.start.line),
                  static_cast<long long>(token.start.column)});
    if (position == nullptr) {
        Py_DECREF(lexeme);
        return nullptr;
    }
    // The Token owns the lexeme and position (steal), and takes a ref on the interned mode (borrow); on
    // an allocation failure inside class_wrap the moved-in Token's destructor releases all three.
    return sb::class_wrap<Token>(Token {token.kind, py_ref::steal(lexeme), py_ref::steal(position),
                                        py_ref::borrow(mode)});
}

// Builds a Python list of C-native Tokens from a token vector, interning the mode string per mode id
// (one PyUnicode per mode, reused across every token in it — the 22% the attribution charged to a
// fresh-per-token mode string). `mode_of(id)` returns the mode NAME for an id. The cache owns the master
// ref; each Token takes its own via build_token_object's borrow. Returns a new list ref, or null (with
// the Python error set) after clearing any partial result.
template <class ModeOf>
PyObject* build_token_list(const std::vector<scilex::token>& tokens,
                           bool                              is_bytes,
                           ModeOf                            mode_of)
{
    PyObject* result = PyList_New(static_cast<Py_ssize_t>(tokens.size()));
    if (result == nullptr) {
        return nullptr;
    }
    std::vector<py_ref> mode_cache;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const std::size_t mode_id {static_cast<std::size_t>(tokens[i].mode_id)};
        if (mode_id >= mode_cache.size()) {
            mode_cache.resize(mode_id + 1);
        }
        if (mode_cache[mode_id].get() == nullptr) {
            const std::string& name {mode_of(tokens[i].mode_id)};
            mode_cache[mode_id] = py_ref::steal(
                PyUnicode_FromStringAndSize(name.data(), static_cast<Py_ssize_t>(name.size())));
            if (mode_cache[mode_id].get() == nullptr) {
                Py_DECREF(result);
                return nullptr;
            }
        }
        PyObject* tok {build_token_object(tokens[i], is_bytes, mode_cache[mode_id].get())};
        if (tok == nullptr) {
            Py_DECREF(result);
            return nullptr;
        }
        PyList_SetItem(result, static_cast<Py_ssize_t>(i), tok); // steals ref
    }
    return result;
}

// Capsule destructor: frees the lexer when the Python handle is collected.
void capsule_free(PyObject* capsule)
{
    delete static_cast<scilex::lexer*>(PyCapsule_GetPointer(capsule, CAPSULE_NAME));
}

// A lazy scan cursor: owns a stable copy of the source (the token views and the
// iterator point into it) and a reference to the lexer capsule (keeping the rules
// alive). The advance is deferred to the *next* scan_next so the current token is
// always returned before its successor's advance can raise — a lex error then
// surfaces only after every valid token preceding it.
struct scan_state
{
    PyObject*              lexer_capsule {nullptr}; // owned ref, keeps the lexer alive
    const scilex::lexer*   lexer         {nullptr}; // borrowed from the capsule (for mode_name)
    PyObject*              source_obj    {nullptr}; // owned ref to the str/bytes; its buffer is borrowed
    bool                   is_bytes      {false};   // output lexeme type follows the input
    scilex::token_iterator it;                      // current position (views into source_obj's buffer)
    scilex::token_iterator end;                     // the end sentinel
    bool                   needs_advance {false};   // advance before the next read?
};

// Frees a scan_state: destroy the cursor (its iterators borrow source_obj's buffer)
// FIRST, then release the borrowed refs — the lifetime order REAL's binding uses too.
void free_scan_state(scan_state* state)
{
    PyObject* source_obj    = state->source_obj;
    PyObject* lexer_capsule = state->lexer_capsule;
    delete state;
    Py_XDECREF(source_obj);
    Py_XDECREF(lexer_capsule);
}

// Capsule destructor: releases the lexer reference and frees the cursor.
void scan_capsule_free(PyObject* capsule)
{
    auto* state = static_cast<scan_state*>(PyCapsule_GetPointer(capsule, SCAN_CAPSULE_NAME));
    if (state != nullptr) {
        free_scan_state(state);
    }
}

// A stream over a lexer: the scilex::token_stream, a reference to the lexer capsule (keeping the rules
// alive), and the lexeme type, fixed by the first chunk. `tail` keeps the last bytes fed -- at least the
// stream's held text plus `stream_context_bytes` before it -- so an error reports the bytes around its
// position the way tokenize does, though the text before them was dropped; `tail_base` is the offset of
// its first byte in the whole text. Trimmed only once it holds twice what it must, so feeding stays
// linear however long the held token grows.
struct stream_state
{
    PyObject*                           lexer_capsule {nullptr}; // owned ref, keeps the lexer alive
    std::optional<scilex::token_stream> stream;                  // engaged once the capsule exists
    int                                 is_bytes      {-1};      // -1 until the first chunk, then 0 or 1
    std::string                         tail;                    // the last bytes fed (see above)
    std::size_t                         tail_base     {0};       // offset of tail[0] in the whole text
    std::atomic<bool>                   busy          {false};   // a feed or finish is running
};

// Holds a stream for one call. A large piece is lexed with the GIL released, so another thread could
// reach the same stream meanwhile; the second caller is refused, as CPython's buffered streams refuse a
// reentrant call, instead of racing on the stream's buffer.
class stream_claim
{
public:
    explicit stream_claim(stream_state& state)
      : state_(&state),
        held_(!state.busy.exchange(true))
    {
        if (!held_) {
            PyErr_SetString(library_type {"RuntimeError", PyExc_RuntimeError}, "a stream is being fed by another thread");
        }
    }
    stream_claim(const stream_claim&)            = delete;
    stream_claim& operator=(const stream_claim&) = delete;
    ~stream_claim()
    {
        if (held_) {
            state_->busy.store(false);
        }
    }
    [[nodiscard]] bool held() const noexcept { return held_; }

private:
    stream_state* state_;
    bool          held_;
};

// Bytes of context an error needs before the stream's held text (the wrapper's window before the byte).
constexpr std::size_t stream_context_bytes = 8;

// Frees a stream_state: destroy the stream (it points at the lexer) FIRST, then release the lexer ref.
void free_stream_state(stream_state* state)
{
    PyObject* lexer_capsule = state->lexer_capsule;
    delete state;
    Py_XDECREF(lexer_capsule);
}

// Capsule destructor: releases the lexer reference and frees the stream.
void stream_capsule_free(PyObject* capsule)
{
    auto* state = static_cast<stream_state*>(PyCapsule_GetPointer(capsule, STREAM_CAPSULE_NAME));
    if (state != nullptr) {
        free_stream_state(state);
    }
}

// Parses a rule's optional `after` or `not_after` field into kinds. None/absent -> empty; otherwise a
// sequence of int. Returns 0 on success, -1 (error set) otherwise.
int parse_kinds(PyObject* obj, std::vector<int>* out, const char* field)
{
    if (obj == nullptr || obj == Py_None) {
        return 0;
    }
    const Py_ssize_t count = PySequence_Size(obj);
    if (count < 0) {
        PyErr_Clear();
        PyErr_Format(sciforge_module_error(), "%s must be a sequence of int kinds", field);
        return -1;
    }
    for (Py_ssize_t i = 0; i < count; ++i) {
        PyObject* item = PySequence_GetItem(obj, i); // new ref
        if (item == nullptr) {
            return -1;
        }
        int        overflow = 0; // past a C long too: the same message as past an int
        const long kind     = PyLong_AsLongAndOverflow(item, &overflow);
        if (kind == -1 && PyErr_Occurred() != nullptr) {
            Py_DECREF(item);
            return -1;
        }
        if (overflow != 0 || kind < std::numeric_limits<int>::min() || kind > std::numeric_limits<int>::max()) {
            PyErr_Format(library_type {"OverflowError", PyExc_OverflowError}, "%s: kind %R does not fit an int", field, item);
            Py_DECREF(item);
            return -1;
        }
        Py_DECREF(item);
        out->push_back(static_cast<int>(kind));
    }
    return 0;
}

// Parses a rule's optional `in_mode` field into mode names. None/absent -> empty
// (the rule lives in the default mode only); otherwise a sequence of str. A bare
// str is rejected (it would silently char-split). Returns 0 on success, -1 (error
// set) otherwise. `obj` must stay alive for the call (its entries are borrowed).
int parse_in_mode(PyObject* obj, std::vector<std::string>* out, const char* param_name)
{
    if (obj == nullptr || obj == Py_None) {
        return 0;
    }
    if (PyUnicode_Check(obj)) {
        PyErr_Format(sciforge_module_error(), "%s must be a sequence of mode names, not a bare str", param_name);
        return -1;
    }
    const Py_ssize_t count = PySequence_Size(obj);
    if (count < 0) {
        PyErr_Clear();
        PyErr_Format(sciforge_module_error(), "%s must be a sequence of str", param_name);
        return -1;
    }
    for (Py_ssize_t i = 0; i < count; ++i) {
        PyObject* name = PySequence_GetItem(obj, i); // new ref
        if (name == nullptr) {
            return -1;
        }
        Py_ssize_t  length = 0;
        const char* text   = PyUnicode_AsUTF8AndSize(name, &length);
        if (text == nullptr) {
            Py_DECREF(name);
            PyErr_Clear();
            PyErr_Format(sciforge_module_error(), "%s entries must be str", param_name);
            return -1;
        }
        out->emplace_back(text, static_cast<std::size_t>(length));
        Py_DECREF(name);
    }
    return 0;
}

// Parses a rule's optional `action` field. None/absent -> no action; otherwise a
// tuple ("push", mode) / ("set", mode) / ("pop",). Returns 0 on success, -1 (error
// set) otherwise. `obj` must stay alive for the call (its strings are borrowed).
int parse_action(PyObject* obj, std::optional<scilex::mode_action>* out)
{
    if (obj == nullptr || obj == Py_None) {
        return 0;
    }
    const char* op_text    = nullptr;
    Py_ssize_t  op_len     = 0;
    const char* target     = nullptr;
    Py_ssize_t  target_len = 0;
    if (PyTuple_Check(obj) == 0 || PyArg_ParseTuple(obj, "s#|s#", &op_text, &op_len, &target, &target_len) == 0) {
        PyErr_Clear();
        PyErr_SetString(sciforge_module_error(),
                        R"(action must be None or a tuple ("push", mode) / ("set", mode) / ("pop",))");
        return -1;
    }
    scilex::mode_action action;
    const std::string   operation {op_text, static_cast<std::size_t>(op_len)};
    if (operation == "push" || operation == "set") {
        if (target == nullptr) {
            PyErr_Format(sciforge_module_error(), "'%s' action needs a target mode", op_text);
            return -1;
        }
        action.operation = operation == "push" ? scilex::mode_action::op::push
                                               : scilex::mode_action::op::set;
        action.target = std::string {target, static_cast<std::size_t>(target_len)};
    }
    else if (operation == "pop") {
        if (target != nullptr) {
            PyErr_SetString(sciforge_module_error(), "'pop' action takes no extra argument");
            return -1;
        }
        action.operation = scilex::mode_action::op::pop;
    }
    else {
        if (operation.find('\0') == std::string::npos) {
            PyErr_Format(sciforge_module_error(), "unknown action '%s' (expected push, pop or set)", op_text);
        }
        else {
            PyErr_Format(sciforge_module_error(), "unknown action %R (expected push, pop or set)",
                         PyTuple_GetItem(obj, 0));
        }
        return -1;
    }
    *out = action;
    return 0;
}

// Parses a rule's optional Level B field: None/absent -> `fallback`; otherwise one of `names` (str), the
// value at the same index of `values`. Returns 0 on success, -1 (error set) otherwise.
template <typename Value, std::size_t Count>
int parse_named(PyObject*                              obj,
                const char*                            field,
                const std::array<const char*, Count>&  names,
                const std::array<Value, Count>&        values,
                const char*                            expected,
                Value*                                 out)
{
    if (obj == nullptr || obj == Py_None) {
        return 0;
    }
    Py_ssize_t  length = 0;
    const char* text   = PyUnicode_Check(obj) != 0 ? PyUnicode_AsUTF8AndSize(obj, &length) : nullptr;
    for (std::size_t i = 0; text != nullptr && i < Count; ++i) {
        if (std::string_view(text, static_cast<std::size_t>(length)) == names[i]) {
            *out = values[i];
            return 0;
        }
    }
    PyErr_Clear();
    PyErr_Format(sciforge_module_error(), "%s must be None or one of %s", field, expected);
    return -1;
}

// The Level B fields' names, and the values they stand for.
constexpr std::array<const char*, 4>         indent_names {"entry", "key", "value", "reset"};
constexpr std::array<scilex::indent_role, 4> indent_values {scilex::indent_role::entry, scilex::indent_role::key,
                                                            scilex::indent_role::value, scilex::indent_role::reset};
constexpr std::array<const char*, 2>         extend_names {"block", "lines"};
constexpr std::array<scilex::extension, 2>   extend_values {scilex::extension::block, scilex::extension::lines};

// Parses a rule's optional continuation pattern: None/absent -> none; otherwise a str. Returns 0 on
// success, -1 (error set) otherwise.
int parse_continuation(PyObject* obj, std::optional<std::string>* out)
{
    if (obj == nullptr || obj == Py_None) {
        return 0;
    }
    Py_ssize_t  length = 0;
    const char* text   = PyUnicode_Check(obj) != 0 ? PyUnicode_AsUTF8AndSize(obj, &length) : nullptr;
    if (text == nullptr) {
        PyErr_Clear();
        PyErr_SetString(sciforge_module_error(), "continuation must be None or a pattern str");
        return -1;
    }
    *out = std::string(text, static_cast<std::size_t>(length));
    return 0;
}

// Parses a rule's optional `line_start` field: None/absent -> anywhere, True -> only at the start of a line,
// False -> only past it.
int parse_line_start(PyObject* obj, std::optional<bool>* out)
{
    if (obj == nullptr || obj == Py_None) {
        return 0;
    }
    if (PyBool_Check(obj) == 0) {
        PyErr_SetString(sciforge_module_error(), "line_start must be None, True or False");
        return -1;
    }
    *out = obj == Py_True;
    return 0;
}

// _scilex.compile(rules, dfa_modes=(), errors, columns, dfa, insignificant_modes=()) -> capsule wrapping a
// scilex::lexer. Each rule is (kind:int, pattern:str, skip:bool) and may carry optional fields: in_mode (a
// sequence of mode-name str), action (a push/pop/set tuple), after and not_after (kinds), and Level B's
// indent ("entry", "key", "value", "reset"), extend ("block", "lines") and continuation (a pattern str),
// and line_start (None, True or False). A bare 3-tuple stays valid (a default-mode rule with no transition). dfa_modes is a sequence of mode names
// to accelerate with a real::dfa fast path (best-effort: an un-DFA-able mode silently stays on Pike — see
// dfa_modes_active). insignificant_modes names the modes that take no part in Level B's indentation; the
// layout pass's significance is applied Python-side in _scilex.layout, unchanged.
PyObject* scilex_compile(PyObject* /*self*/, PyObject* args)
{
    PyObject*   rules_obj     = nullptr;
    PyObject*   dfa_modes_obj  = nullptr; // optional sequence of mode names (borrowed)
    const char* errors_str     = nullptr; // optional "raise" (default) or "token"
    const char* columns_str    = nullptr; // optional "bytes" (default) / "codepoints" / "utf16"
    const char* dfa_str        = nullptr; // optional "auto" (default) / "requested"
    PyObject*   quiet_obj      = nullptr; // optional sequence of insignificant mode names (borrowed)
    if (PyArg_ParseTuple(args, "O|OzzzO", &rules_obj, &dfa_modes_obj, &errors_str, &columns_str, &dfa_str, &quiet_obj) == 0) {
        return nullptr;
    }
    const std::string_view dfa_name {dfa_str == nullptr ? "auto" : dfa_str};
    if (dfa_name != "auto" && dfa_name != "requested") {
        PyErr_Format(library_type {"ValueError", PyExc_ValueError}, "dfa must be 'auto' or 'requested', not '%s'", dfa_str);
        return nullptr;
    }
    const scilex::dfa_policy dfa {dfa_name == "auto" ? scilex::dfa_policy::automatic : scilex::dfa_policy::requested};
    std::vector<std::string> dfa_modes;
    if (parse_in_mode(dfa_modes_obj, &dfa_modes, "dfa_modes") < 0) {
        return nullptr; // not a sequence of names (error set)
    }
    std::vector<std::string> insignificant;
    if (parse_in_mode(quiet_obj, &insignificant, "insignificant_modes") < 0) {
        return nullptr;
    }
    scilex::error_policy errors = scilex::error_policy::raise;
    if (errors_str != nullptr) {
        const std::string name {errors_str};
        if (name == "token") {
            errors = scilex::error_policy::token;
        }
        else if (name != "raise") {
            PyErr_Format(library_type {"ValueError", PyExc_ValueError}, "errors must be 'raise' or 'token', not '%s'", errors_str);
            return nullptr;
        }
    }
    scilex::column_unit columns = scilex::column_unit::bytes;
    if (columns_str != nullptr) {
        const std::string name {columns_str};
        if (name == "codepoints") {
            columns = scilex::column_unit::codepoints;
        }
        else if (name == "utf16") {
            columns = scilex::column_unit::utf16;
        }
        else if (name != "bytes") {
            PyErr_Format(library_type {"ValueError", PyExc_ValueError},
                         "columns must be 'bytes', 'codepoints', or 'utf16', not '%s'", columns_str);
            return nullptr;
        }
    }
    const Py_ssize_t count = PySequence_Size(rules_obj);
    if (count < 0) {
        return nullptr; // not a sequence (error already set)
    }
    try {
        std::vector<scilex::rule> rules;
        rules.reserve(static_cast<std::size_t>(count));
        for (Py_ssize_t i = 0; i < count; ++i) {
            PyObject* item = PySequence_GetItem(rules_obj, i); // new ref
            if (item == nullptr) {
                return nullptr;
            }
            int         kind        = 0;
            const char* pattern     = nullptr;
            Py_ssize_t  pattern_len = 0; // s#: a NUL in the pattern is a byte of it, as in C++
            int         skip        = 0;
            PyObject*   in_mode_obj = nullptr; // optional 4th field (borrowed)
            PyObject*   action_obj  = nullptr; // optional 5th field (borrowed)
            PyObject*   after_obj   = nullptr; // optional 6th field (borrowed)
            PyObject*   not_obj     = nullptr; // optional 7th field (borrowed)
            PyObject*   indent_obj  = nullptr; // optional 8th field (borrowed)
            PyObject*   extend_obj  = nullptr; // optional 9th field (borrowed)
            PyObject*   cont_obj    = nullptr; // optional 10th field (borrowed)
            PyObject*   line_obj    = nullptr; // optional 11th field (borrowed)
            const int   parsed      = PyArg_ParseTuple(item, "is#p|OOOOOOOO", &kind, &pattern, &pattern_len, &skip, &in_mode_obj,
                                                       &action_obj, &after_obj, &not_obj, &indent_obj, &extend_obj,
                                                       &cont_obj, &line_obj);
            // pattern, in_mode_obj and action_obj all borrow from `item` — read them
            // (copying through) before releasing it.
            std::string                        pattern_copy {parsed != 0 && pattern != nullptr
                                                             ? std::string {pattern, static_cast<std::size_t>(pattern_len)}
                                                             : std::string {}};
            std::vector<std::string>           in_mode;
            std::optional<scilex::mode_action> action;
            std::vector<int>                   after;
            std::vector<int>                   not_after;
            scilex::indent_role                indent {scilex::indent_role::none};
            scilex::extension                  extend {scilex::extension::none};
            std::optional<std::string>         continuation;
            std::optional<bool>                line_start;
            const bool                         extras_ok = parsed != 0
                                                           && parse_in_mode(in_mode_obj, &in_mode, "in_mode") == 0
                                                           && parse_action(action_obj, &action) == 0
                                                           && parse_kinds(after_obj, &after, "after") == 0
                                                           && parse_kinds(not_obj, &not_after, "not_after") == 0
                                                           && parse_named(indent_obj, "indent", indent_names, indent_values,
                                                                          "'entry', 'key', 'value', 'reset'", &indent) == 0
                                                           && parse_named(extend_obj, "extend", extend_names, extend_values,
                                                                          "'block', 'lines'", &extend) == 0
                                                           && parse_continuation(cont_obj, &continuation) == 0
                                                           && parse_line_start(line_obj, &line_start) == 0;
            Py_DECREF(item);
            if (parsed == 0 || !extras_ok) {
                return nullptr; // PyArg / parse_in_mode / parse_action set the error
            }
            try {
                scilex::rule built {kind, real::regex(pattern_copy), skip != 0};
                built.in_mode   = std::move(in_mode);
                built.action    = action;
                built.after     = std::move(after);
                built.not_after = std::move(not_after);
                built.indent    = indent;
                built.extend    = extend;
                if (continuation) {
                    built.continuation.emplace(*continuation);
                }
                built.at_line_start = line_start;
                rules.push_back(std::move(built));
            }
            catch (const real::regex_error& error) {
                // what() already reads "regex_error at <offset>: <cause>"; prefix the rule.
                PyErr_Format(sciforge_module_error(), "rule %zd: %s", i, error.what());
                return nullptr;
            }
        }
        auto* lexer = new scilex::lexer(std::move(rules), std::move(insignificant),
                                        std::vector<std::string>(dfa_modes.begin(), dfa_modes.end()),
                                        errors, columns, dfa);
        PyObject* capsule = PyCapsule_New(lexer, CAPSULE_NAME, capsule_free);
        if (capsule == nullptr) {
            delete lexer;
            return nullptr;
        }
        return capsule;
    }
    catch (...) {
        return set_cpp_error();
    }
}

// _scilex.dfa_modes_active(handle) -> the mode names actually accelerated by a DFA fast
// path. A mode requested in compile()'s dfa_modes but rejected (an un-DFA-able assertion,
// or a DFA that would change an answer) is absent — it fell back to Pike. Dispatched via def<>:
// caster<scilex::lexer*> extracts the capsule, caster<std::vector<std::string>> builds the
// list (the Python wrapper wraps either a tuple or a list in list(), so it is unchanged).
std::vector<std::string> dfa_modes_active(scilex::lexer* lexer)
{
    return lexer->dfa_modes_active();
}

// _scilex.pike_rules(handle, mode) -> the indices of the rules of `mode` that run on the per-rule
// path (every rule of an unaccelerated mode; in an accelerated one, those its DFA cannot take).
std::vector<std::size_t> pike_rules(scilex::lexer* lexer, std::string mode)
{
    return lexer->pike_rules(mode);
}

// _scilex.column_unit(handle) -> the unit position columns are counted in ("bytes",
// "codepoints", or "utf16"). The position does not carry the unit; the lexer declares it here.
std::string column_unit(scilex::lexer* lexer)
{
    switch (lexer->columns()) {
        case scilex::column_unit::codepoints: return "codepoints";
        case scilex::column_unit::utf16:      return "utf16";
        case scilex::column_unit::bytes:      break;
    }
    return "bytes";
}

// A list of int kinds, or nullptr with the error set.
PyObject* kinds_list(const std::vector<int>& kinds)
{
    PyObject* out = PyList_New(0);
    for (std::size_t i = 0; out != nullptr && i < kinds.size(); ++i) {
        PyObject* kind = PyLong_FromLong(kinds[i]);
        if (kind == nullptr || PyList_Append(out, kind) != 0) {
            Py_XDECREF(kind);
            Py_DECREF(out);
            return nullptr;
        }
        Py_DECREF(kind);
    }
    return out;
}

// _scilex.parse_grammar(text, origin) -> (rules, names, insignificant_modes): the .lex grammar parsed by
// scilex/grammar.hpp,
// each rule as the (kind, pattern, skip, in_mode, action) tuple compile() takes, so the Python and CLI
// grammars go through one parser. A malformed grammar raises scilex.GrammarError carrying .line,
// .column and .cause.
PyObject* scilex_parse_grammar(PyObject* /*self*/, PyObject* args)
{
    const char* text   = nullptr;
    Py_ssize_t  size   = 0;
    const char* origin = "<string>";
    if (PyArg_ParseTuple(args, "s#|s", &text, &size, &origin) == 0) {
        return nullptr;
    }
    try {
        const scilex::grammar parsed {scilex::parse_grammar(std::string_view(text, static_cast<std::size_t>(size)),
                                                            origin)};
        PyObject* rules = PyList_New(0);
        PyObject* names = PyList_New(0);
        bool      ok    = rules != nullptr && names != nullptr;
        for (std::size_t i = 0; ok && i < parsed.rules.size(); ++i) {
            const scilex::rule& r {parsed.rules[i]};
            PyObject* in_mode = PyList_New(0);
            ok = in_mode != nullptr;
            for (std::size_t m = 0; ok && m < r.in_mode.size(); ++m) {
                PyObject* name = PyUnicode_FromStringAndSize(r.in_mode[m].data(), static_cast<Py_ssize_t>(r.in_mode[m].size()));
                ok = name != nullptr && PyList_Append(in_mode, name) == 0;
                Py_XDECREF(name);
            }
            PyObject* action = nullptr;
            if (ok) {
                if (!r.action) {
                    action = Py_NewRef(Py_None);
                }
                else if (r.action->operation == scilex::mode_action::op::pop) {
                    action = Py_BuildValue("(s)", "pop");
                }
                else {
                    action = Py_BuildValue("(ss#)", r.action->operation == scilex::mode_action::op::push ? "push" : "set",
                                           r.action->target.data(), static_cast<Py_ssize_t>(r.action->target.size()));
                }
                ok = action != nullptr;
            }
            const std::string_view pattern {r.pattern.pattern()};
            PyObject*              tuple   = nullptr;
            const bool             indented {scilex::takes_part(r) || r.continuation.has_value()};
            if (ok && (indented || r.at_line_start.has_value())) {
                // A Level B rule: the 10-tuple Lexer normalizes it to; one bound to the line's start: the 11-tuple.
                PyObject*        after     = kinds_list(r.after);
                PyObject*        not_after = kinds_list(r.not_after);
                const char*      role      {r.indent == scilex::indent_role::none ? nullptr
                                            : indent_names[static_cast<std::size_t>(r.indent) - 1]};
                const char*      how       {r.extend == scilex::extension::none ? nullptr
                                            : extend_names[static_cast<std::size_t>(r.extend) - 1]};
                const std::string_view more {r.continuation ? r.continuation->pattern() : std::string_view {}};
                const char* const      cont {r.continuation ? more.data() : nullptr};
                const auto             size {static_cast<Py_ssize_t>(more.size())};
                if (after != nullptr && not_after != nullptr) {
                    tuple = r.at_line_start
                            ? Py_BuildValue("(is#OOOOOzzz#O)", r.kind, pattern.data(), static_cast<Py_ssize_t>(pattern.size()),
                                            r.skip ? Py_True : Py_False, in_mode, action, after, not_after, role, how, cont,
                                            size, *r.at_line_start ? Py_True : Py_False)
                            : Py_BuildValue("(is#OOOOOzzz#)", r.kind, pattern.data(), static_cast<Py_ssize_t>(pattern.size()),
                                            r.skip ? Py_True : Py_False, in_mode, action, after, not_after, role, how, cont,
                                            size);
                }
                Py_XDECREF(after);
                Py_XDECREF(not_after);
            }
            else if (ok && r.after.empty() && r.not_after.empty()) {
                tuple = Py_BuildValue("(is#OOO)", r.kind, pattern.data(), static_cast<Py_ssize_t>(pattern.size()),
                                      r.skip ? Py_True : Py_False, in_mode, action);
            }
            else if (ok) { // a predicated rule: the 7-tuple Lexer normalizes it to
                PyObject* after     = kinds_list(r.after);
                PyObject* not_after = kinds_list(r.not_after);
                tuple = after == nullptr || not_after == nullptr
                        ? nullptr
                        : Py_BuildValue("(is#OOOOO)", r.kind, pattern.data(), static_cast<Py_ssize_t>(pattern.size()),
                                        r.skip ? Py_True : Py_False, in_mode, action, after, not_after);
                Py_XDECREF(after);
                Py_XDECREF(not_after);
            }
            ok = tuple != nullptr && PyList_Append(rules, tuple) == 0;
            Py_XDECREF(tuple);
            Py_XDECREF(action);
            Py_XDECREF(in_mode);
            PyObject* name = ok ? PyUnicode_FromStringAndSize(parsed.names[i].data(), static_cast<Py_ssize_t>(parsed.names[i].size()))
                                : nullptr;
            ok = name != nullptr && PyList_Append(names, name) == 0;
            Py_XDECREF(name);
        }
        PyObject* quiet = ok ? PyList_New(0) : nullptr;
        ok = quiet != nullptr;
        for (std::size_t m = 0; ok && m < parsed.insignificant_modes.size(); ++m) {
            const std::string& mode {parsed.insignificant_modes[m]};
            PyObject*          name = PyUnicode_FromStringAndSize(mode.data(), static_cast<Py_ssize_t>(mode.size()));
            ok = name != nullptr && PyList_Append(quiet, name) == 0;
            Py_XDECREF(name);
        }
        if (!ok) {
            Py_XDECREF(rules);
            Py_XDECREF(names);
            Py_XDECREF(quiet);
            return nullptr;
        }
        PyObject* result = PyTuple_Pack(3, rules, names, quiet);
        Py_DECREF(rules);
        Py_DECREF(names);
        Py_DECREF(quiet);
        return result;
    }
    catch (const scilex::grammar_error& error) {
        PyObject* type = error_subclass("GrammarError");
        PyObject* exc  = PyObject_CallFunction(type, "s", error.what());
        if (exc != nullptr) {
            PyObject* line   = PyLong_FromSize_t(error.line());
            PyObject* column = PyLong_FromSize_t(error.column());
            PyObject* cause  = PyUnicode_FromStringAndSize(error.cause().data(), static_cast<Py_ssize_t>(error.cause().size()));
            if (line != nullptr && column != nullptr && cause != nullptr) {
                PyObject_SetAttrString(exc, "line", line);
                PyObject_SetAttrString(exc, "column", column);
                PyObject_SetAttrString(exc, "cause", cause);
            }
            Py_XDECREF(line);
            Py_XDECREF(column);
            Py_XDECREF(cause);
            PyErr_SetObject(type, exc);
            Py_DECREF(exc);
        }
        Py_DECREF(type);
        return nullptr;
    }
    catch (...) {
        return set_cpp_error();
    }
}

// _scilex.end_of(handle, text, lexeme, offset, line, column) -> (offset, line, column): where the token
// with that lexeme and start ends in text, under the lexer's column unit (scilex::lexer::end_of). The
// lexeme must be the bytes of text at offset -- the check that the token was lexed from this text.
PyObject* scilex_end_of(PyObject* /*self*/, PyObject* args)
{
    PyObject*  capsule    = nullptr;
    PyObject*  text_obj   = nullptr;
    PyObject*  lexeme_obj = nullptr;
    Py_ssize_t offset     = 0;
    Py_ssize_t line       = 0;
    Py_ssize_t column     = 0;
    if (PyArg_ParseTuple(args, "OOOnnn", &capsule, &text_obj, &lexeme_obj, &offset, &line, &column) == 0) {
        return nullptr;
    }
    auto* lexer = static_cast<scilex::lexer*>(PyCapsule_GetPointer(capsule, CAPSULE_NAME));
    if (lexer == nullptr) {
        return nullptr;
    }
    const char* text_data   = nullptr;
    Py_ssize_t  text_size   = 0;
    const char* lexeme_data = nullptr;
    Py_ssize_t  lexeme_size = 0;
    bool        text_bytes  = false;
    bool        lex_bytes   = false;
    if (read_source(text_obj, &text_data, &text_size, &text_bytes) < 0
        || read_source(lexeme_obj, &lexeme_data, &lexeme_size, &lex_bytes) < 0) {
        return nullptr;
    }
    if (offset < 0 || line < 1 || column < 1 || offset > text_size || lexeme_size > text_size - offset
        || std::string_view(text_data + offset, static_cast<std::size_t>(lexeme_size))
             != std::string_view(lexeme_data, static_cast<std::size_t>(lexeme_size))) {
        PyErr_SetString(library_type {"ValueError", PyExc_ValueError}, "end_of: the token was not lexed from this source");
        return nullptr;
    }
    const std::string_view text {text_data, static_cast<std::size_t>(text_size)};
    const scilex::token    tok {0, text.substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(lexeme_size)),
                                scilex::position {static_cast<std::size_t>(offset), static_cast<std::size_t>(line),
                                                  static_cast<std::size_t>(column)}};
    const scilex::position end {lexer->end_of(text, tok)};
    return Py_BuildValue("(nnn)", static_cast<Py_ssize_t>(end.offset), static_cast<Py_ssize_t>(end.line),
                         static_cast<Py_ssize_t>(end.column));
}

// _scilex.tokenize(handle, text, eof=False) -> list of (kind, lexeme, offset, line,
// column). With eof true a terminal end_of_input token is appended.
PyObject* scilex_tokenize(PyObject* /*self*/, PyObject* args)
{
    PyObject* capsule  = nullptr;
    PyObject* text_obj = nullptr;
    int       eof      = 0;
    if (PyArg_ParseTuple(args, "OO|p", &capsule, &text_obj, &eof) == 0) {
        return nullptr;
    }
    auto* lexer = static_cast<scilex::lexer*>(PyCapsule_GetPointer(capsule, CAPSULE_NAME));
    if (lexer == nullptr) {
        return nullptr; // wrong capsule (error already set)
    }
    const char* data     = nullptr;
    Py_ssize_t  size     = 0;
    bool        is_bytes = false;
    if (read_source(text_obj, &data, &size, &is_bytes) < 0) {
        return nullptr; // not str/bytes (TypeError set)
    }
    // text_obj is a borrowed argument — alive for the whole call and immutable, so
    // its buffer is stable even while the GIL is released below.
    const std::string_view   text {data, static_cast<std::size_t>(size)};
    const scilex::eof_policy  policy {eof != 0 ? scilex::eof_policy::append : scilex::eof_policy::omit};
    PyObject*                result = nullptr;
    try {
        // Phase 1 — scan (GIL released past the threshold; the tokens' lexeme views
        // point into `text`, i.e. text_obj's stable buffer). Phase 2 — build the
        // Python list under the GIL.
        std::vector<scilex::token> tokens;
        if (size >= gil_release_collect_min_bytes) {
            const GilRelease unlocked;
            tokens = lexer->tokenize(text, policy);
        }
        else {
            tokens = lexer->tokenize(text, policy);
        }
        result = build_token_list(tokens, is_bytes,
                                  [&](std::size_t id) -> const std::string& { return lexer->mode_name(id); });
    }
    catch (const scilex::lex_error& error) {
        set_positioned_error(error.what(), error.where(), "LexError");
        result = nullptr;
    }
    catch (...) {
        result = set_cpp_error();
    }
    return result;
}

// _scilex.scan_start(handle, text, eof=False) -> a lazy scan-cursor capsule.
// The first token is produced eagerly here (so an error at the first position is
// raised now); subsequent tokens come one at a time from scan_next.
PyObject* scilex_scan_start(PyObject* /*self*/, PyObject* args)
{
    PyObject* capsule  = nullptr;
    PyObject* text_obj = nullptr;
    int       eof      = 0;
    if (PyArg_ParseTuple(args, "OO|p", &capsule, &text_obj, &eof) == 0) {
        return nullptr;
    }
    auto* lexer = static_cast<scilex::lexer*>(PyCapsule_GetPointer(capsule, CAPSULE_NAME));
    if (lexer == nullptr) {
        return nullptr; // wrong capsule (error already set)
    }
    const char* data     = nullptr;
    Py_ssize_t  size     = 0;
    bool        is_bytes = false;
    if (read_source(text_obj, &data, &size, &is_bytes) < 0) {
        return nullptr; // not str/bytes (TypeError set)
    }
    auto* state = new scan_state;
    // Keep refs to the lexer (its rules) and the source (its borrowed buffer backs
    // the iterator and every token's lexeme view); both must outlive the cursor.
    state->lexer_capsule = Py_NewRef(capsule);
    state->lexer         = lexer; // borrowed; the capsule ref above keeps it alive
    state->source_obj    = Py_NewRef(text_obj);
    state->is_bytes      = is_bytes;
    try {
        const scilex::eof_policy policy {eof != 0 ? scilex::eof_policy::append : scilex::eof_policy::omit};
        // Construct the iterator over the borrowed source — runs the first advance (may throw).
        state->it = scilex::token_iterator(*lexer, std::string_view(data, static_cast<std::size_t>(size)), policy);
    }
    catch (const scilex::lex_error& error) {
        free_scan_state(state);
        set_positioned_error(error.what(), error.where(), "LexError");
        return nullptr;
    }
    catch (...) {
        free_scan_state(state);
        return set_cpp_error();
    }
    PyObject* cursor = PyCapsule_New(state, SCAN_CAPSULE_NAME, scan_capsule_free);
    if (cursor == nullptr) {
        free_scan_state(state);
        return nullptr;
    }
    return cursor;
}

// _scilex.scan_next(cursor) -> the next (kind, lexeme, offset, line, column) tuple,
// or None once the scan is exhausted. Raises scilex.error (with position) if a
// position matches no rule — but only after every token before it has been yielded.
PyObject* scilex_scan_next(PyObject* /*self*/, PyObject* args)
{
    PyObject* capsule = nullptr;
    if (PyArg_ParseTuple(args, "O", &capsule) == 0) {
        return nullptr;
    }
    auto* state = static_cast<scan_state*>(PyCapsule_GetPointer(capsule, SCAN_CAPSULE_NAME));
    if (state == nullptr) {
        return nullptr; // wrong capsule (error already set)
    }
    if (state->it == state->end) {
        Py_RETURN_NONE;
    }
    if (state->needs_advance) {
        try {
            ++(state->it); // advance past the token returned last time (may throw)
        }
        catch (const scilex::lex_error& error) {
            state->it = state->end; // stop: the cursor is now exhausted
            set_positioned_error(error.what(), error.where(), "LexError");
            return nullptr;
        }
        catch (...) {
            state->it = state->end;
            return set_cpp_error();
        }
        if (state->it == state->end) {
            Py_RETURN_NONE;
        }
    }
    state->needs_advance = true;
    // The lazy path builds one Token per call (no bulk interning — the scan contract is per-token); the
    // mode string is created here and handed to the Token, which takes its own reference.
    const std::string& mode_name {state->lexer->mode_name(state->it->mode_id)};
    const py_ref       mode {py_ref::steal(
                                 PyUnicode_FromStringAndSize(mode_name.data(),
                                                             static_cast<Py_ssize_t>(mode_name.size())))};
    if (mode.get() == nullptr) {
        return nullptr;
    }
    return build_token_object(*state->it, state->is_bytes, mode.get());
}

// _scilex.stream_start(handle) -> a stream capsule at the start of the text.
PyObject* scilex_stream_start(PyObject* /*self*/, PyObject* args)
{
    PyObject* capsule = nullptr;
    if (PyArg_ParseTuple(args, "O", &capsule) == 0) {
        return nullptr;
    }
    auto* lexer = static_cast<scilex::lexer*>(PyCapsule_GetPointer(capsule, CAPSULE_NAME));
    if (lexer == nullptr) {
        return nullptr; // wrong capsule (error already set)
    }
    auto* state = new stream_state;
    state->lexer_capsule = Py_NewRef(capsule);
    state->stream.emplace(*lexer);
    PyObject* stream = PyCapsule_New(state, STREAM_CAPSULE_NAME, stream_capsule_free);
    if (stream == nullptr) {
        free_stream_state(state);
        return nullptr;
    }
    return stream;
}

// Builds the Python list for tokens a stream returned, in the stream's lexeme type (str when no chunk
// fixed one). Their lexemes view the stream's buffer, so this runs before the stream is touched again.
PyObject* stream_token_list(const stream_state& state, const std::vector<scilex::token>& tokens)
{
    const auto* lexer = static_cast<const scilex::lexer*>(PyCapsule_GetPointer(state.lexer_capsule, CAPSULE_NAME));
    if (lexer == nullptr) {
        return nullptr;
    }
    return build_token_list(tokens, state.is_bytes == 1,
                            [&](std::size_t id) -> const std::string& { return lexer->mode_name(id); });
}

// _scilex.stream_feed(stream, chunk) -> list: appends chunk (str or bytes, the type of the first chunk)
// and returns the tokens no text still to come can change. A piece of 4 KB or more is lexed with the GIL
// released, under the stream_claim that refuses a second caller.
PyObject* scilex_stream_feed(PyObject* /*self*/, PyObject* args)
{
    PyObject* capsule   = nullptr;
    PyObject* chunk_obj = nullptr;
    if (PyArg_ParseTuple(args, "OO", &capsule, &chunk_obj) == 0) {
        return nullptr;
    }
    auto* state = static_cast<stream_state*>(PyCapsule_GetPointer(capsule, STREAM_CAPSULE_NAME));
    if (state == nullptr) {
        return nullptr; // wrong capsule (error already set)
    }
    const char* data     = nullptr;
    Py_ssize_t  size     = 0;
    bool        is_bytes = false;
    if (read_source(chunk_obj, &data, &size, &is_bytes) < 0) {
        return nullptr; // not str/bytes (TypeError set)
    }
    if (state->is_bytes >= 0 && (state->is_bytes == 1) != is_bytes) {
        PyErr_SetString(library_type {"TypeError", PyExc_TypeError}, state->is_bytes == 1 ? "stream fed str after bytes"
                                                              : "stream fed bytes after str");
        return nullptr;
    }
    const stream_claim claim {*state};
    if (!claim.held()) {
        return nullptr;
    }
    state->is_bytes = is_bytes ? 1 : 0;
    // chunk_obj is a borrowed argument -- alive for the whole call and immutable, so its buffer is
    // stable while the GIL is released below; the stream copies it before returning.
    const std::string_view chunk {data, static_cast<std::size_t>(size)};
    try {
        state->tail.append(chunk);
        std::vector<scilex::token> tokens;
        if (size >= gil_release_collect_min_bytes) {
            const GilRelease unlocked;
            tokens = state->stream->feed(chunk);
        }
        else {
            tokens = state->stream->feed(chunk);
        }
        PyObject* result = stream_token_list(*state, tokens);
        const std::size_t keep {state->stream->buffered() + stream_context_bytes};
        if (state->tail.size() > 2 * keep) {
            const std::size_t drop {state->tail.size() - keep};
            state->tail.erase(0, drop);
            state->tail_base += drop;
        }
        return result;
    }
    catch (const scilex::lex_error& error) {
        PyObject* decided = stream_token_list(*state, error.decided());
        if (decided == nullptr) {
            return nullptr; // building the list failed: that error stands
        }
        set_positioned_error(error.what(), error.where(), "LexError", decided);
        Py_DECREF(decided);
        return nullptr;
    }
    catch (...) {
        return set_cpp_error();
    }
}

// _scilex.stream_finish(stream) -> list: ends the text and returns the tokens that remain.
PyObject* scilex_stream_finish(PyObject* /*self*/, PyObject* args)
{
    PyObject* capsule = nullptr;
    if (PyArg_ParseTuple(args, "O", &capsule) == 0) {
        return nullptr;
    }
    auto* state = static_cast<stream_state*>(PyCapsule_GetPointer(capsule, STREAM_CAPSULE_NAME));
    if (state == nullptr) {
        return nullptr; // wrong capsule (error already set)
    }
    const stream_claim claim {*state};
    if (!claim.held()) {
        return nullptr;
    }
    try {
        std::vector<scilex::token> tokens;
        if (state->stream->buffered() >= static_cast<std::size_t>(gil_release_collect_min_bytes)) {
            const GilRelease unlocked;
            tokens = state->stream->finish();
        }
        else {
            tokens = state->stream->finish();
        }
        return stream_token_list(*state, tokens);
    }
    catch (const scilex::lex_error& error) {
        PyObject* decided = stream_token_list(*state, error.decided());
        if (decided == nullptr) {
            return nullptr; // building the list failed: that error stands
        }
        set_positioned_error(error.what(), error.where(), "LexError", decided);
        Py_DECREF(decided);
        return nullptr;
    }
    catch (...) {
        return set_cpp_error();
    }
}

// _scilex.stream_buffered(stream) -> int: the bytes the stream holds (scilex::token_stream::buffered).
PyObject* scilex_stream_buffered(PyObject* /*self*/, PyObject* args)
{
    PyObject* capsule = nullptr;
    if (PyArg_ParseTuple(args, "O", &capsule) == 0) {
        return nullptr;
    }
    auto* state = static_cast<stream_state*>(PyCapsule_GetPointer(capsule, STREAM_CAPSULE_NAME));
    if (state == nullptr) {
        return nullptr;
    }
    const stream_claim claim {*state};
    if (!claim.held()) {
        return nullptr;
    }
    return PyLong_FromSize_t(state->stream->buffered());
}

// _scilex.stream_window(stream) -> (offset, bytes): the last bytes fed and the offset of the first in the
// whole text -- enough to show the bytes around a stream error, whose text before them was dropped.
PyObject* scilex_stream_window(PyObject* /*self*/, PyObject* args)
{
    PyObject* capsule = nullptr;
    if (PyArg_ParseTuple(args, "O", &capsule) == 0) {
        return nullptr;
    }
    auto* state = static_cast<stream_state*>(PyCapsule_GetPointer(capsule, STREAM_CAPSULE_NAME));
    if (state == nullptr) {
        return nullptr;
    }
    return Py_BuildValue("(ny#)", static_cast<Py_ssize_t>(state->tail_base), state->tail.data(),
                         static_cast<Py_ssize_t>(state->tail.size()));
}

// _scilex.layout(tokens) -> list. Rewrites an end_of_input-terminated sequence of
// (kind, lexeme, offset, line, column) tuples with synthetic newline/indent/dedent
// tokens inserted from each line's indentation; returns the same tuple shape.
PyObject* scilex_layout(PyObject* /*self*/, PyObject* args)
{
    PyObject*   seq               = nullptr;
    PyObject*   insignificant_obj = nullptr; // optional: an iterable of mode names
    const char* source            = nullptr; // optional: the UTF-8 text the tokens came from
    Py_ssize_t  source_length     = 0;
    const char* tabs_name         = "columns";
    PyObject*   entries_obj       = nullptr; // optional: the kinds of the entry rules (Level B)
    PyObject*   values_obj        = nullptr; // optional: the kinds of the value rules (Level B)
    if (PyArg_ParseTuple(args, "O|Oz#sOO", &seq, &insignificant_obj, &source, &source_length, &tabs_name, &entries_obj,
                         &values_obj)
        == 0) {
        return nullptr;
    }
    scilex::layout_roles roles;
    if (parse_kinds(entries_obj, &roles.entries, "entry_kinds") < 0 || parse_kinds(values_obj, &roles.values, "value_kinds") < 0) {
        return nullptr; // not a sequence of ints (error set)
    }
    const std::string_view tabs_view {tabs_name};
    if (tabs_view != "columns" && tabs_view != "python") {
        PyErr_Format(library_type {"ValueError", PyExc_ValueError}, "tabs must be 'columns' or 'python', not '%s'", tabs_name);
        return nullptr;
    }
    const scilex::tab_policy tabs {tabs_view == "python" ? scilex::tab_policy::python : scilex::tab_policy::columns};
    if (tabs == scilex::tab_policy::python && source == nullptr) {
        PyErr_SetString(library_type {"ValueError", PyExc_ValueError}, "tabs='python' measures the source's indentation: pass source=");
        return nullptr;
    }
    const Py_ssize_t count = PySequence_Size(seq);
    if (count < 0) {
        return nullptr; // not a sequence (error already set)
    }
    std::vector<std::string> insignificant;
    if (parse_in_mode(insignificant_obj, &insignificant, "insignificant_modes") < 0) {
        return nullptr; // not a sequence of mode names (error set)
    }
    PyObject* result = nullptr;
    try {
        // Re-derive a self-consistent mode-id space from the tuples' mode names:
        // "default" is id 0 (so the synthetic NEWLINE/INDENT/DEDENT, which carry mode
        // id 0, stay significant), then each distinct name in first-seen order. The
        // significance policy is built from that name set and the insignificant set.
        std::map<std::string, std::size_t> mode_id;
        std::vector<std::string>           names;
        const auto intern = [&mode_id, &names](const std::string& name) -> std::size_t {
            const auto [position, inserted] {mode_id.emplace(name, names.size())};
            if (inserted) {
                names.push_back(name);
            }
            return position->second;
        };
        intern("default"); // id 0

        // Own every lexeme's bytes (reserved so addresses stay stable as the token
        // views below point into them); rebuild the scilex::token sequence.
        std::vector<std::string>   lexemes;
        std::vector<scilex::token> input;
        lexemes.reserve(static_cast<std::size_t>(count));
        input.reserve(static_cast<std::size_t>(count));
        for (Py_ssize_t i = 0; i < count; ++i) {
            PyObject* item = PySequence_GetItem(seq, i); // new ref
            if (item == nullptr) {
                return nullptr;
            }
            int         kind   = 0;
            const char* lexeme = nullptr;
            Py_ssize_t  length = 0;
            Py_ssize_t  offset = 0;
            Py_ssize_t  line   = 0;
            Py_ssize_t  column = 0;
            const char* mode     = nullptr; // optional 6th field (the mode name)
            Py_ssize_t  mode_len = 0;
            const int   parsed   = PyArg_ParseTuple(item, "is#nnn|s#", &kind, &lexeme, &length,
                                                     &offset, &line, &column, &mode, &mode_len);
            const std::string mode_name {parsed != 0 && mode != nullptr
                                         ? std::string {mode, static_cast<std::size_t>(mode_len)}
                                         : std::string {"default"}};
            if (parsed != 0) {
                lexemes.emplace_back(lexeme != nullptr ? lexeme : "", static_cast<std::size_t>(length));
            }
            Py_DECREF(item);
            if (parsed == 0) {
                return nullptr; // not a (kind, lexeme, offset, line, column[, mode]) tuple
            }
            const scilex::position where {static_cast<std::size_t>(offset),
                                          static_cast<std::size_t>(line),
                                          static_cast<std::size_t>(column)};
            input.push_back(scilex::token {kind, std::string_view(lexemes.back()), where, intern(mode_name)});
        }
        std::vector<bool> mode_significant(names.size(), true);
        for (std::size_t i = 0; i < names.size(); ++i) {
            mode_significant[i] = std::find(insignificant.begin(), insignificant.end(), names[i])
                                  == insignificant.end();
        }
        const std::vector<scilex::token> out {
            source == nullptr ? scilex::layout(input, mode_significant, roles)
                              : scilex::layout(input, std::string_view(source, static_cast<std::size_t>(source_length)),
                                               tabs, mode_significant, roles)};
        // Layout is a str/indentation pass, so its synthetic and re-emitted tokens are str lexemes.
        result = build_token_list(out, /*is_bytes=*/false,
                                  [&](std::size_t id) -> const std::string& { return names[id]; });
    }
    catch (const scilex::layout_error& error) {
        set_positioned_error(error.what(), error.where(), "LayoutError");
        result = nullptr;
    }
    catch (const std::invalid_argument& error) {
        PyErr_SetString(library_type {"ValueError", PyExc_ValueError}, error.what());
        result = nullptr;
    }
    catch (...) {
        result = set_cpp_error();
    }
    return result;
}

// The REAL version this extension was COMPILED against (baked from real/version.hpp at build time).
// Consumers assert it is at least the pinned version so a stale build/install fails loudly rather than
// silently running old semantics (e.g. ASCII shorthands after REAL made them Unicode).
PyObject* scilex_real_version(PyObject* /*self*/, PyObject* /*unused*/)
{
    return PyUnicode_FromString(REAL_VERSION_STRING);
}

// version() -> the SciLex version this extension was compiled from (scilex/version.hpp): the package refuses an
// extension of another version at import, a stale in-place build.
PyObject* scilex_version(PyObject* /*self*/, PyObject* /*unused*/)
{
    return PyUnicode_FromString(SCILEX_VERSION_STRING);
}

} // namespace

// The per-binding capsule caster (the documented pattern): extracts the owned lexer from
// its handle for def<>-dispatched functions. A wrong/null capsule becomes a cast_error,
// which the dispatch turns into a TypeError.
namespace sciforge::binding {
template <>
struct caster<scilex::lexer*> {
    static scilex::lexer* from_python(PyObject* obj)
    {
        auto* lexer = static_cast<scilex::lexer*>(PyCapsule_GetPointer(obj, CAPSULE_NAME));
        if (lexer == nullptr) {
            PyErr_Clear();
            throw cast_error("expected a scilex.lexer handle");
        }
        return lexer;
    }
};
} // namespace sciforge::binding

// The declarative module surface. compile and scan_start are owned-capsule factories and
// tokenize/scan_next/layout raise positioned errors (carrying .offset/.line/.column) that
// the generic dispatch cannot reproduce, so all five stay manual PyCFunctions registered
// through m.raw; only dfa_modes_active (a plain value return, no positioned error) is
// def<>-dispatched.
SCIFORGE_MODULE(_scilex, "scilex.error", m)
{
    m.raw("compile", scilex_compile, METH_VARARGS,
          "compile(rules, dfa_modes=(), errors='raise', columns='bytes', dfa='auto')\n"
          "Compile an ordered list of rules into a lexer handle.\n\n"
          "Args:\n"
          "    rules (sequence): Each rule is (kind:int, pattern:str, skip:bool) and may\n"
          "        carry two optional fields: in_mode (a sequence of mode-name str; empty\n"
          "        means the default mode) and action (None, or a transition tuple\n"
          "        (\"push\", mode) / (\"set\", mode) / (\"pop\",)).\n"
          "    dfa_modes (sequence): Mode names to accelerate with a DFA fast path. Best-\n"
          "        effort: an un-DFA-able mode silently stays on Pike (see dfa_modes_active).\n"
          "    errors (str): 'raise' (default, unchanged: raise at the first unlexable byte)\n"
          "        or 'token' (recover, emitting one ERROR-kind token per unlexable run).\n"
          "    columns (str): the unit a token's column is counted in — 'bytes' (default,\n"
          "        unchanged), 'codepoints', or 'utf16' (the LSP unit). Read it back with\n"
          "        column_unit(handle); the position does not carry it.\n\n"
          "Returns:\n"
          "    capsule: An opaque compiled-lexer handle for tokenize()/scan_start().\n\n"
          "Raises:\n"
          "    error: If a pattern is an invalid regex, a transition targets an empty mode,\n"
          "        or dfa_modes names an unknown mode.\n"
          "    ValueError: If errors is not 'raise' or 'token'.");
    m.def<&dfa_modes_active>("dfa_modes_active",
                             "dfa_modes_active(handle) -> list[str]\n"
                             "The mode names with at least one rule on a DFA (a mode where no rule can be --\n"
                             "an un-DFA-able assertion, or a match() that is not the longest -- is absent).");
    m.def<&pike_rules>("pike_rules",
                       "pike_rules(handle, mode) -> list[int]\n"
                       "The indices of the rules of mode that run on the per-rule path.");
    m.def<&column_unit>("column_unit",
                        "column_unit(handle) -> str\n"
                        "The unit each token's column is counted in: 'bytes', 'codepoints', or 'utf16'.\n"
                        "Positions do not carry the unit; the lexer declares it here.");
    m.raw("version", scilex_version, METH_NOARGS,
          "version() -> str\n"
          "--\n\n"
          "The SciLex version this extension was compiled from (scilex/version.hpp).");
    m.raw("real_version", scilex_real_version, METH_NOARGS,
          "real_version() -> str\n"
          "The REAL version this compiled extension was built against (real/version.hpp), so a stale\n"
          "build or install can be detected by comparing it to the pinned real-regex version.");
    m.raw("parse_grammar", scilex_parse_grammar, METH_VARARGS,
          "parse_grammar(text, origin='<string>') -> (rules, names, insignificant_modes)\n"
          "Parse a .lex grammar (scilex/grammar.hpp) into compile()-ready rule tuples and their names.\n\n"
          "Raises:\n"
          "    GrammarError: On a malformed line or an invalid pattern (.line, .column, .cause).");
    m.raw("end_of", scilex_end_of, METH_VARARGS,
          "end_of(handle, text, lexeme, offset, line, column) -> (offset, line, column)\n"
          "Where the token with this lexeme and start ends in text, under the lexer's column unit.\n\n"
          "Raises:\n"
          "    ValueError: If lexeme is not the bytes of text at offset.");
    m.raw("tokenize", scilex_tokenize, METH_VARARGS,
          "tokenize(handle, text, eof=False)\n"
          "Eagerly tokenize text with a compiled-lexer handle.\n\n"
          "Args:\n"
          "    handle (capsule): A handle from compile().\n"
          "    text (str): The source to tokenize.\n"
          "    eof (bool): Append a terminal end_of_input token.\n\n"
          "Returns:\n"
          "    list: (kind, lexeme, offset, line, column, mode) tuples, skip matches omitted.\n\n"
          "Raises:\n"
          "    error: If some position is matched by no rule (carrying .offset/.line/.column).");
    m.raw("scan_start", scilex_scan_start, METH_VARARGS,
          "scan_start(handle, text, eof=False)\n"
          "Begin a lazy scan; returns a cursor capsule for scan_next().\n\n"
          "Args:\n"
          "    handle (capsule): A handle from compile().\n"
          "    text (str): The source to scan.\n"
          "    eof (bool): Yield a terminal end_of_input token.\n\n"
          "Returns:\n"
          "    capsule: A scan cursor; pass it to scan_next().\n\n"
          "Raises:\n"
          "    error: If the first position is matched by no rule.");
    m.raw("scan_next", scilex_scan_next, METH_VARARGS,
          "scan_next(cursor)\n"
          "Return the next token tuple from a scan cursor, or None at the end.\n\n"
          "Args:\n"
          "    cursor (capsule): A cursor from scan_start().\n\n"
          "Returns:\n"
          "    tuple | None: (kind, lexeme, offset, line, column, mode), or None when exhausted.\n\n"
          "Raises:\n"
          "    error: If some position is matched by no rule (after earlier tokens are yielded).");
    m.raw("stream_start", scilex_stream_start, METH_VARARGS,
          "stream_start(handle)\n"
          "Begin a stream over text fed in pieces; returns a stream capsule for stream_feed().\n\n"
          "Args:\n"
          "    handle (capsule): A handle from compile().\n\n"
          "Returns:\n"
          "    capsule: A stream at the start of the text.");
    m.raw("stream_feed", scilex_stream_feed, METH_VARARGS,
          "stream_feed(stream, chunk)\n"
          "Append chunk and return the tokens no text still to come can change.\n\n"
          "Args:\n"
          "    stream (capsule): A stream from stream_start().\n"
          "    chunk (str | bytes): The next piece of the text, of the first chunk's type.\n\n"
          "Returns:\n"
          "    list: Tokens in source order, positions in the whole text, skip matches omitted.\n\n"
          "Raises:\n"
          "    error: Where tokenize would raise on the whole text, once the text decides it\n"
          "        (carrying .offset/.line/.column), or after stream_finish().\n"
          "    TypeError: If chunk is not str or bytes, or not the first chunk's type.");
    m.raw("stream_finish", scilex_stream_finish, METH_VARARGS,
          "stream_finish(stream)\n"
          "End the text and return the tokens that remain.\n\n"
          "Args:\n"
          "    stream (capsule): A stream from stream_start().\n\n"
          "Returns:\n"
          "    list: The remaining tokens in source order.\n\n"
          "Raises:\n"
          "    error: Where tokenize would raise on the whole text, or when called twice.");
    m.raw("stream_buffered", scilex_stream_buffered, METH_VARARGS,
          "stream_buffered(stream) -> int\n"
          "The bytes the stream holds: from the first token not yet returned to the end of what was fed.");
    m.raw("stream_window", scilex_stream_window, METH_VARARGS,
          "stream_window(stream) -> (offset, bytes)\n"
          "The last bytes fed and the offset of the first in the whole text (an error's surroundings).");
    m.raw("layout", scilex_layout, METH_VARARGS,
          "layout(tokens, insignificant=(), source=None, tabs='columns', entry_kinds=(), value_kinds=())\n"
          "Insert NEWLINE/INDENT/DEDENT tokens from indentation (mode-aware).\n\n"
          "Args:\n"
          "    tokens (sequence): An end_of_input-terminated sequence of\n"
          "        (kind, lexeme, offset, line, column, mode) tuples.\n"
          "    insignificant (sequence): Mode names whose tokens carry no layout\n"
          "        structure (Layout Awareness Level A); empty is the positional pass.\n"
          "    source (str | None): The text the tokens were lexed from (UTF-8 offsets).\n"
          "    tabs (str): 'columns' (a tab is one column) or 'python' (CPython's rule,\n"
          "        which needs source).\n"
          "    entry_kinds, value_kinds (sequence): The kinds of the entry and value rules\n"
          "        (Layout Awareness Level B): the node past an entry opens a block at its\n"
          "        column as a collection; none is the positional pass.\n\n"
          "Returns:\n"
          "    list: The layout-aware tuples (still end_of_input-terminated).\n\n"
          "Raises:\n"
          "    error: On a dedent to an indentation no open block used, or tabs and spaces mixed\n"
          "        so that a level is ambiguous under tabs='python' (with .offset/.line/.column).\n"
          "    ValueError: On an unknown tabs, tabs='python' without source, or a token beyond source.\n"
          "    error: On entry_kinds or value_kinds not a sequence of int kinds.");

    // C-native value types (the bulk-tokenization diet): built once, in C, instead of a C tuple that
    // Python re-wraps. The attribute surface, __eq__/__hash__/__repr__ and the manual constructors match
    // the former pure-Python classes exactly.
    m.type<Position>("scilex.Position")
    .def_init<&make_position>(sb::arg("offset"), sb::arg("line"), sb::arg("column"))
    .def_prop_ro<&position_offset>("offset", "0-based byte offset of the position")
    .def_prop_ro<&position_line>("line", "1-based line of the position")
    .def_prop_ro<&position_column>("column", "1-based column of the position, in the lexer's column unit (bytes by default)")
    .def_repr<&position_repr>()
    .def_richcompare<&position_eq>()
    .def_hash<&position_hash>();

    m.type<Token>("scilex.Token")
    .def_init<&make_token>(sb::arg("kind"), sb::arg("lexeme"), sb::arg("position"),
                           sb::arg("mode") = "default")
    .def_prop_ro<&token_kind>("kind", "the token kind (int)")
    .def_prop_ro<&token_lexeme>("lexeme", "the matched text (str or bytes)")
    .def_prop_ro<&token_position>("position", "the Position of the first byte")
    .def_prop_ro<&token_mode>("mode", "the name of the mode the token was lexed in")
    .def_prop_ro<&token_offset>("offset", "position.offset — 0-based byte offset")
    .def_prop_ro<&token_line>("line", "position.line — 1-based line")
    .def_prop_ro<&token_column>("column", "position.column — 1-based column, in the lexer's column unit")
    .def_repr<&token_repr>()
    .def_richcompare<&token_eq>()
    .def_hash<&token_hash>();
}
