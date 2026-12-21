/**
 * @file coverage.h
 * @brief DSL coverage: which forms, branches and functions of a state_exec program ran.
 *
 * The plan is transfix/workstreams `ariadne-coverage/PLAN.md` (ACV). This file holds its
 * state_exec layer (3.1):
 *
 * - source_origin: where a program's text came from (a file, the position of the text's first
 *   character, the YAML scalar style it was written in, a key path).
 * - coverage_registry: what was parsed. A host makes one and owns it (never a static or a
 *   thread-local: the writable-data scan forbids them) and names it in parse_options::coverage.
 *   Each program the parser reads is registered: every list in it is classified (code form,
 *   syntax list, quoted data, macro template; a code form may be a decision with arms) and keyed
 *   by its element vector's address, which the evaluator's frames share with the parser's tree.
 *   The registry keeps every registered list alive until reset(), so no address is reused while
 *   it could still be looked up. It maps an address to a stable key (file, line, column, kind)
 *   that does not depend on the process.
 * - coverage_shard: hit counts by address, written by one thread with no lock (an evaluation
 *   context's own), and merged into the registry between pumps.
 *
 * The stackless evaluator counts into the shard its context names (exec_context::coverage; null:
 * no counting): every list form step_init reaches, the arm each decision takes, and each call of
 * a DSL function. A scheduler binds a shard of its own (scheduler::set_coverage,
 * async_scheduler::set_coverage; an exec_group's options::coverage), registers the scripts it
 * parses, and merges the shard when it goes or when its owner asks between pumps.
 *
 * A host joins texts into one program (Ariadne runs a scope's functions ahead of each program):
 * a program whose whole text was recorded nowhere is credited run by run, each run of sibling
 * forms whose text was recorded (add_text) to that text's origins. The registry's counts become a
 * shard's `dsl` layer (coverage_file.h) at collect().
 */
#ifndef CVC_STATE_EXEC_COVERAGE_H
#define CVC_STATE_EXEC_COVERAGE_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/parser.h> // list_span
#include <cvc/state/state_exec/types.h>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cvc::state_exec {

struct coverage_file; // coverage_file.h

// -- Origins ----------------------------------------------------------------------------------

/// How a program's text sits in its file: a whole script file, or the YAML scalar style it was
/// written in. It decides how a position in the text maps to one in the file (map_to_file).
enum class source_style : std::uint8_t {
  none,          ///< the text is the file's own (a `.sx` script, a whole file)
  literal,       ///< a YAML literal block (`|`): its lines are the file's, each indented alike
  folded,        ///< a YAML folded block (`>`): as literal, exact while nothing was folded
  plain,         ///< a plain YAML scalar
  single_quoted, ///< a '...' YAML scalar
  double_quoted, ///< a "..." YAML scalar
};

/// Where a list starts in a text that ran, and where it is written in the text it was made from.
/// An .ari field written in clew (docs/CLEW.md) runs as the s-expressions it reads into: its
/// origin maps each of their lists back to the clew line it was written as (clew_to_sexp,
/// printer.h). Positions are 1-based, columns in bytes.
struct text_remap {
  std::uint32_t run_line = 0, run_column = 0; ///< in the text that ran
  std::uint32_t line = 0, column = 0;         ///< in the text as written
  bool operator==(const text_remap &) const = default;
};

/// Where a program's text came from.
struct source_origin {
  std::string file;         ///< the file as the host names it; empty: <anonymous>
  std::uint32_t line = 1;   ///< the line of the text's first character in `file` (1-based)
  std::uint32_t column = 1; ///< its column (1-based, in bytes)
  source_style style = source_style::none;
  std::string key_path; ///< the YAML key path, e.g. `root[3].button.on`; empty for a script
  /// The text ran as another text: where its lists start in that one, sorted by where they start
  /// in the text that ran. Empty: the text ran as written.
  std::vector<text_remap> remap;

  bool operator==(const source_origin &) const = default;
};

/// The file position of a text position (both 1-based) for a text from `origin`. Exact for a
/// script file and a literal block, and for any style on the text's first line. A folded block or
/// a flow scalar whose line breaks YAML folded maps lines after the first approximately. With a
/// remap, the text position is a list's in the text that ran, first mapped to where the list is
/// written; a position that starts no list there has no file position ({0, 0}).
struct file_position {
  std::uint32_t line = 0;
  std::uint32_t column = 0;
  bool operator==(const file_position &) const = default;
};
file_position map_to_file(const source_origin &origin, std::uint32_t text_line,
                          std::uint32_t text_column);

// -- The classifier's labels (form_class.h) ---------------------------------------------------

/// What a list is to the stackless evaluator (stackless_evaluator::step_init).
enum class list_kind : std::uint8_t {
  code,   ///< a form: evaluated (it reaches step_init as a frame's expression) when control
          ///< gets there. A decision point is a code form with arms (list_class::arms).
  syntax, ///< read by a special form, never evaluated: a parameter list, let's bindings and each
          ///< (name value), a catch or finally clause and a catch's (Type var), a class's method
          ///< definitions and its (Parent), a call's head when it is a list (an error), and what
          ///< these hold outside their code positions
  data,   ///< quoted data ('x, (quote x)), and the lists inside a macro template: not evaluated
          ///< as itself, unless eval runs it later (then it is recorded where it runs)
  macro_template, ///< a defmacro body form: it counts as run when its macro expands (the
                  ///< expansion is a copy: the lists inside it are data)
};

/// The branch point a code form is (ACV 2.3), if any.
enum class decision_kind : std::uint8_t {
  none,
  if_,       ///< arms: then, else (an implicit nil when there is none)
  and_,      ///< arms: one per operand, the operand that decided
  or_,       ///< arms: one per operand, the operand that decided
  while_,    ///< arms: the condition seen true, seen false
  for_,      ///< arms: iterated, empty
  try_,      ///< arms: the body ended normally, then one per catch clause (that clause ran)
  with_lock, ///< arms: acquired, refused, timed out
};

/// A list's label.
struct list_class {
  list_kind kind = list_kind::code;
  decision_kind decision = decision_kind::none;
  std::uint32_t arms = 0; ///< a decision's arms; 0 for any other list
  bool operator==(const list_class &) const = default;
};

/// The name of a kind, as the stable key and reports spell it.
const char *to_string(list_kind kind);
const char *to_string(decision_kind kind);

// -- Shards -----------------------------------------------------------------------------------

namespace detail {

/// Counts by key in one open-addressed table (linear probing over a power-of-two array; no erase
/// but clear()): what a shard's single writer increments, with no lock and no allocation once the
/// table has grown to its keys.
template <class Key, class Hash> class count_table {
public:
  struct entry {
    Key key{};
    std::uint64_t count = 0; ///< 0: an empty slot
  };

  /// Add `n` to `key`'s count. True when the key was not counted yet (since the last clear()).
  bool add(const Key &key, std::uint64_t n = 1) {
    if (n == 0)
      return false;
    if ((_size + 1) * 4 > _slots.size() * 3)
      grow();
    const std::size_t mask = _slots.size() - 1;
    for (std::size_t i = Hash{}(key)&mask;; i = (i + 1) & mask) {
      entry &e = _slots[i];
      if (e.count == 0) {
        e.key = key;
        e.count = n;
        ++_size;
        return true;
      }
      if (e.key == key) {
        e.count += n;
        return false;
      }
    }
  }

  std::uint64_t get(const Key &key) const {
    if (_slots.empty())
      return 0;
    const std::size_t mask = _slots.size() - 1;
    for (std::size_t i = Hash{}(key)&mask;; i = (i + 1) & mask) {
      const entry &e = _slots[i];
      if (e.count == 0)
        return 0;
      if (e.key == key)
        return e.count;
    }
  }

  std::size_t size() const { return _size; }
  bool empty() const { return _size == 0; }
  /// Empty every slot; the array is kept.
  void clear() {
    for (entry &e : _slots)
      e = entry{};
    _size = 0;
  }
  /// Call f(key, count) for every key counted.
  template <class F> void for_each(F &&f) const {
    for (const entry &e : _slots)
      if (e.count != 0)
        f(e.key, e.count);
  }

private:
  std::vector<entry> _slots;
  std::size_t _size = 0;

  void grow() {
    std::vector<entry> old = std::move(_slots);
    _slots.assign(old.empty() ? 64 : old.size() * 2, entry{});
    _size = 0;
    for (const entry &e : old)
      if (e.count != 0)
        add(e.key, e.count);
  }
};

/// A pointer's hash for count_table (the low bits of an allocation's address are alike).
struct address_hash {
  std::size_t operator()(const void *p) const noexcept {
    std::uint64_t x = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p));
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return static_cast<std::size_t>(x);
  }
};

/// An address and a number: a decision form and one of its arms, or a function's key and how it
/// names the function (coverage_shard::function, function_form).
struct tagged_address {
  const void *list = nullptr;
  std::uint32_t n = 0;
  bool operator==(const tagged_address &) const = default;
};
struct tagged_address_hash {
  std::size_t operator()(const tagged_address &k) const noexcept {
    const std::uint64_t mix = static_cast<std::uint64_t>(k.n) * 0x9e3779b97f4a7c15ULL;
    return address_hash{}(k.list) ^ static_cast<std::size_t>(mix);
  }
};

} // namespace detail

/// Hits by address, from one writer: an evaluation context's own (ACV 3.1). Not thread-safe; the
/// thread that steps the context is the only one that writes it, and a host merges it into the
/// registry (coverage_registry::merge) only between pumps, or when the context goes.
///
/// An address names one list only while that list lives. A registered list lives as long as the
/// registry, but one the evaluator built (a program's (begin ...), a loop's body, a call's) goes
/// when its frame does, and a list registered after that can have its address. So each hook has a
/// form taking the list itself, which the evaluator uses: the shard keeps each list it counts until
/// it is merged (or cleared), and a hit is never credited to a list that did not run. The forms
/// taking an address are for a list some other owner keeps alive. With coverage on, then, the
/// lists a context built and ran stay until its shard merges.
///
/// ACV-8: a shard that follows a registry's context (follow(); the schedulers do) counts each hit
/// in the tables of the context in force when it counts it (coverage_registry::set_context: the
/// document test running, or 0 for none), so the registry can say which test ran what. The context
/// is read once per hit, with coverage on only.
class coverage_shard {
public:
  /// One context's counts.
  struct tables {
    detail::count_table<const void *, detail::address_hash> forms;
    detail::count_table<const void *, detail::address_hash> evaluator_forms;
    detail::count_table<const void *, detail::address_hash> templates;
    detail::count_table<detail::tagged_address, detail::tagged_address_hash> arms;
    detail::count_table<detail::tagged_address, detail::tagged_address_hash> functions;

    bool empty() const {
      return forms.empty() && evaluator_forms.empty() && templates.empty() && arms.empty() &&
             functions.empty();
    }
    void clear() {
      forms.clear();
      evaluator_forms.clear();
      templates.clear();
      arms.clear();
      functions.clear();
    }
  };

  /// Count each hit in the context `context` names when it is counted (a registry's
  /// context_source()); null: every hit in context 0.
  void follow(const std::atomic<std::uint32_t> *context) { _context = context; }

  /// A form ran: `list` is the element vector of the list the evaluator inits.
  void form(const void *list) { now().forms.add(list); }
  void form(const list_ptr &list) { keep(now().forms.add(list.get()), list); }
  /// A form ran that the evaluator may have built itself: a (begin ...) (the one it makes of a
  /// body of several forms, of a program's top-level forms, of a finally clause) or a call of one
  /// of its own natives (a head named %...). It counts as form() when `list` is registered (a
  /// program's own begin), else as the evaluator's own (coverage_registry::evaluator_hits()), not
  /// as unmapped.
  void evaluator_form(const void *list) { now().evaluator_forms.add(list); }
  void evaluator_form(const list_ptr &list) { keep(now().evaluator_forms.add(list.get()), list); }
  /// A user macro expanded: `list` is its template, or one of the forms of the (begin ...)
  /// defmacro makes of several. It counts for a list registered as a macro template
  /// (list_kind::macro_template) and is dropped for any other (that begin, a template's data).
  void macro_template(const void *list) { now().templates.add(list); }
  void macro_template(const list_ptr &list) { keep(now().templates.add(list.get()), list); }
  /// A decision form took arm `arm` (decision_kind's arms, in order).
  void arm(const void *form, std::uint32_t arm) { now().arms.add({form, arm}); }
  void arm(const list_ptr &form, std::uint32_t arm) {
    keep(now().arms.add({form.get(), arm}), form);
  }
  /// A function was entered (its body pushed), its body starting with the list `first_body`.
  void function(const void *first_body) { now().functions.add({first_body, 0}); }
  void function(const list_ptr &first_body) {
    keep(now().functions.add({first_body.get(), 0}), first_body);
  }
  /// A function was entered whose body starts with an atom: `form` is the list that defined it
  /// (the lambda, the defun or the class method).
  void function_form(const void *form) { now().functions.add({form, 1}); }
  void function_form(const list_ptr &form) { keep(now().functions.add({form.get(), 1}), form); }
  /// A DSL function `cls` was entered (a call pushed its body, a generator was made of it):
  /// function() of its first body form, or, for a body that starts with an atom, function_form()
  /// of the list that defined it (closure::body_expr, which keeps it when coverage made the
  /// closure). A closure made without coverage has neither: unmapped.
  void call(const closure &cls);

  bool empty() const {
    if (!_now.empty())
      return false;
    for (const auto &[context, t] : _others)
      if (!t.empty())
        return false;
    return true;
  }
  /// Empty every context's tables (their arrays are kept) and let go of the lists kept.
  void clear() {
    _now.clear();
    for (auto &[context, t] : _others)
      t.clear();
    _alive.clear();
  }
  /// How many lists it keeps (the evaluator's hooks): those it counted since it last merged, once
  /// for each context it counted them in.
  std::size_t kept() const { return _alive.size(); }

  /// Call f(context, tables) for each context it has counted in (and the one in force).
  template <class F> void for_each_context(F &&f) const {
    f(_now_context, _now);
    for (const auto &[context, t] : _others)
      f(context, t);
  }

  /// The tables of the context it counted in last (all of them for a shard that follows none).
  const detail::count_table<const void *, detail::address_hash> &forms() const {
    return _now.forms;
  }
  const detail::count_table<const void *, detail::address_hash> &evaluator_forms() const {
    return _now.evaluator_forms;
  }
  const detail::count_table<const void *, detail::address_hash> &templates() const {
    return _now.templates;
  }
  const detail::count_table<detail::tagged_address, detail::tagged_address_hash> &arms() const {
    return _now.arms;
  }
  const detail::count_table<detail::tagged_address, detail::tagged_address_hash> &
  functions() const {
    return _now.functions;
  }

private:
  tables _now;                    // the context in force when it last counted
  std::uint32_t _now_context = 0; // ... and which one that is
  // The other contexts it has counted in, each once (never _now_context).
  std::vector<std::pair<std::uint32_t, tables>> _others;
  const std::atomic<std::uint32_t> *_context = nullptr; // follow()
  std::vector<list_ptr> _alive; // each list a list_ptr hook counted, once per context

  // The tables to count a hit in: those of the context in force.
  tables &now() {
    if (_context) {
      const std::uint32_t c = _context->load(std::memory_order_relaxed);
      if (c != _now_context) [[unlikely]]
        switch_to(c);
    }
    return _now;
  }
  void switch_to(std::uint32_t context);
  void keep(bool fresh, const list_ptr &list) {
    if (fresh)
      _alive.push_back(list);
  }
};

// -- The registry -----------------------------------------------------------------------------

/// A list's stable key: where it starts in its file, and what it is. Two processes (or hosts)
/// that read the same file give the same keys, so their counts add.
struct coverage_key {
  std::string file;
  std::uint32_t line = 0;   ///< 1-based, in `file`
  std::uint32_t column = 0; ///< 1-based, in bytes
  list_kind kind = list_kind::code;
  bool shared = false; ///< the text has other origins too (ACV-D3): credited to each of them
  bool operator==(const coverage_key &) const = default;
};

/// What was parsed, by address: the host's, for the run (see the file comment). Thread-safe:
/// every member takes the registry's mutex. It is touched when a program is parsed and when a
/// shard merges, never per step.
class coverage_registry {
public:
  using origin_id = std::uint32_t; ///< 0: none (<anonymous>)
  static constexpr std::uint32_t npos = std::numeric_limits<std::uint32_t>::max();

  coverage_registry();
  ~coverage_registry();
  coverage_registry(const coverage_registry &) = delete;
  coverage_registry &operator=(const coverage_registry &) = delete;

  /// The id of `origin`: the same one for an equal origin added before, else a new one (1, 2, ...).
  origin_id add_origin(const source_origin &origin);
  /// The origin `id` names; id 0, or one never given, is an empty (anonymous) origin.
  source_origin origin(origin_id id) const;

  /// Record that `text` was written at `origin` (a loader does, for each DSL scalar it reads, a
  /// templated one under its template's origin). A program registered with no origin of its own
  /// and exactly this text is credited to every origin recorded for it (ACV-D3); with two or more
  /// it is shared. A program whose whole text was recorded nowhere is credited in parts: a run of
  /// sibling lists in it whose text is this one (leading whitespace and `;` comments, and trailing
  /// whitespace, left out of both) is credited to this text's origins, at the run's place in it.
  /// Adding the same pair again changes nothing.
  void add_text(std::string_view text, origin_id origin);
  /// The origins recorded for `text`, in the order they were first added.
  std::vector<origin_id> origins_of_text(std::string_view text) const;

  /// Register a program the parser read (parse(), parse_all() and script_reader call this when
  /// parse_options::coverage is set): its top-level forms, its text, where its lists are in the
  /// text (parser::spans()), and its origin (0: those recorded for the text, if any, else the
  /// recorded runs of it, add_text(); what is in none is <anonymous>). Every list in `forms` is
  /// classified and kept alive until reset(). A list registered already (the same vector, still
  /// alive) keeps its first registration. Returns the program's index.
  std::size_t register_program(std::vector<value_t> forms, std::string_view text,
                               std::vector<list_span> spans, origin_id origin = 0);

  /// One registered list.
  struct list_info {
    std::size_t program = 0;     ///< its program's index
    std::uint32_t index = 0;     ///< its index in the program (pre-order: a list before its own)
    std::uint32_t parent = npos; ///< the index of the list it is in, npos for a top-level form
    std::uint32_t line = 0;      ///< where it starts in the program's text (0: no span recorded)
    std::uint32_t column = 0;
    list_class cls;
  };
  /// What the registry knows of the list whose element vector is `list`, if it was registered.
  std::optional<list_info> find(const void *list) const;
  /// Every list of program `program`, in pre-order (list_info::index).
  std::vector<list_info> lists(std::size_t program) const;

  /// A function a program defines: a lambda, a defun or a class method.
  struct function_info {
    std::string name;          ///< the defun's name, `Class.method`, or `lambda`
    std::uint32_t form = 0;    ///< the defining list's index in the program
    std::uint32_t body = npos; ///< its first body form's index; npos when that is an atom
  };
  std::vector<function_info> functions(std::size_t program) const;

  /// One registered program.
  struct program_info {
    std::vector<origin_id> origins; ///< empty: <anonymous>, or credited in parts (`segments`)
    bool shared = false;            ///< credited to two or more origins (ACV-D3)
    std::size_t lists = 0;
    std::size_t functions = 0;
    std::size_t segments = 0; ///< with no origins of its own: the runs of it credited (add_text)
  };
  std::size_t programs() const;
  program_info program(std::size_t program) const;

  /// The stable keys of a registered list: one for each origin its program (or the run of it the
  /// list is in) is credited to, its position mapped into that origin's file. Empty for a list
  /// credited to none, or one never registered.
  std::vector<coverage_key> keys_of(const void *list) const;
  /// The same for list `list` (list_info::index) of program `program`.
  std::vector<coverage_key> keys_of(std::size_t program, std::uint32_t list) const;

  /// Add `shard`'s counts and clear it. A hit on an address never registered (a list a program
  /// built while it ran, a macro's expansion) counts as unmapped, and so does an arm a form does
  /// not have. Only while nothing writes the shard: between pumps, or when its context goes.
  void merge(coverage_shard &shard);
  /// Counts merged so far.
  std::uint64_t form_hits(const void *list) const;
  std::uint64_t arm_hits(const void *form, std::uint32_t arm) const;
  std::uint64_t function_hits(std::size_t program, std::size_t function) const;
  std::uint64_t unmapped() const;
  /// Hits merged on lists of <anonymous> programs (counted in form_hits too).
  std::uint64_t anonymous_hits() const;
  /// Hits merged on lists the evaluator built itself (coverage_shard::evaluator_form) that no
  /// program registered: neither a program's form nor unmapped.
  std::uint64_t evaluator_hits() const;

  /// Every count merged so far for one program, by index.
  struct program_counts {
    std::vector<std::uint64_t> forms;             ///< by list index (list_info::index)
    std::vector<std::vector<std::uint64_t>> arms; ///< by list index; empty for a non-decision
    std::vector<std::uint64_t> functions;         ///< by function index (functions())
  };
  program_counts counts(std::size_t program) const;

  /// Add the counts merged so far to `out` as its `dsl` layer (coverage_file.h), made even when
  /// nothing ran: a record per counted thing that ran, by its key (keys_of(), kind as
  /// to_string(list_kind)), with counter `hits` for a code form or macro template that ran, a
  /// record of kind `branch` with counter "0", "1", ... for each arm a decision took, and one of
  /// kind `function` at the defining list with counter `calls`. Lists credited to no origin are
  /// left out (their hits are anonymous_hits()); `out`'s unmapped and anonymous counts are left
  /// as they are. The part of those counts made in each context (ACV-8) becomes that context's
  /// test's `dsl` layer (coverage_file::tests), the same records for its hits alone.
  void collect(coverage_file &out) const;

  // -- Contexts (ACV-8) -------------------------------------------------------------------------

  /// A context a run's hits are credited to besides the totals: a document test, by its
  /// document's file (as the records name files) and its name.
  struct context_info {
    std::string file;
    std::string name;
    bool operator==(const context_info &) const = default;
  };
  /// The id of the context (file, name): the same one for the same pair added before, else a new
  /// one (1, 2, ...).
  std::uint32_t add_context(const std::string &file, const std::string &name);
  /// The context `id` names; an empty one for 0 or an id never given.
  context_info context_of(std::uint32_t id) const;
  /// Put context `id` in force (0: none, the default) for every shard that follows this registry
  /// (coverage_shard::follow(&context_source()), as the schedulers' do) and for the document
  /// table's runtime hooks. A hit goes to the context in force when it is counted: exactly so on
  /// the thread that switches, give or take a few steps near a switch on any other.
  void set_context(std::uint32_t id) { _context.store(id, std::memory_order_release); }
  /// The context in force.
  std::uint32_t context() const { return _context.load(std::memory_order_acquire); }
  /// What a shard follows.
  const std::atomic<std::uint32_t> &context_source() const { return _context; }

  /// Forget every program and count, freeing the lists kept alive. Origins, texts and contexts
  /// stay (they describe the documents and their tests, not a run), and so do their ids.
  void reset();

private:
  struct program_rec;
  struct location {
    std::uint32_t program;
    std::uint32_t list;
  };

  // An origin of a recorded text, and where the text's first form starts in it (add_text).
  struct text_origin {
    origin_id id = 0;
    std::uint32_t line = 1;
    std::uint32_t column = 1;
  };

  mutable std::mutex _mutex;
  std::vector<source_origin> _origins;                    // [id - 1]
  std::unordered_map<std::string, origin_id> _origin_ids; // by the origin's fields (add_origin)
  std::unordered_map<std::string, std::vector<origin_id>> _texts;
  // The recorded texts trimmed (add_text), and how long they are: what a run of a program's
  // lists is matched against.
  std::unordered_map<std::string, std::vector<text_origin>> _trimmed;
  std::unordered_map<std::size_t, std::uint32_t> _trimmed_sizes; // size -> how many
  std::size_t _trimmed_longest = 0;
  std::vector<std::unique_ptr<program_rec>> _programs;
  std::unordered_map<const void *, location> _by_address;
  std::uint64_t _unmapped = 0;
  std::uint64_t _anonymous_hits = 0;
  std::uint64_t _evaluator_hits = 0;
  std::vector<context_info> _contexts;    // [id - 1]
  std::atomic<std::uint32_t> _context{0}; // the one in force (set_context)

  const location *locate(const void *list) const; // _mutex held
  list_info info_of(const location &at) const;    // _mutex held
  // Add n hits to a form, in context `context` too (0: none).
  void count_form(const location &at, std::uint64_t n, std::uint32_t context); // _mutex held
  // The keys of list `list` of `p`, as keys_of() gives them.
  void keys_locked(const program_rec &p, std::uint32_t list,
                   std::vector<coverage_key> &out) const; // _mutex held
  // Credit `p`'s recorded runs (add_text), its text being `text` and its lists at `spans`.
  void find_segments(program_rec &p, std::string_view text,
                     const std::vector<list_span> &spans) const; // _mutex held
};

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_COVERAGE_H
