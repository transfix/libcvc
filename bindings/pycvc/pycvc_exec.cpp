// pycvc_exec.cpp — Exec implementation: run DSL programs in an app's context
// and bridge Python callables into the DSL as native_fn values.
// clang-format off
#include <Python.h>
// clang-format on

#include "pycvc_exec.h"

#include "pycvc_value.h" // the shared value_t <-> Python conversion

#include <algorithm>
#include <atomic>
#include <cerrno> // EAGAIN, for a raw stream that would block
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h> // ExecPool's batches pump on the app's pool
#include <cvc/core/spawn_set.h> // a pooled Exec's spawn set (S3-Q13)
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>      // Exec's async functions run through its host
#include <cvc/state/state_exec/async_scheduler.h> // Exec drives a private async scheduler
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/detail/lock_home.h> // the Exec's lock home: blocking_sinks, progress
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/exec_group.h> // a pooled Exec's scheduler is a group's
#include <cvc/state/state_exec/heap.h>       // Exec::tracked_objects
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/lock_manager.h> // the app's lock manager (Exec::lock_query)
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h> // kPumpedElsewhereError
#include <cvc/state/state_exec/stdio_pump.h> // Exec.run's stdin, stdout and stderr (IO-2c)
#include <cvc/state/state_exec/stdlib.h>    // the Exec's random_stream
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

namespace pycvc {

namespace {
using namespace cvc::state_exec;
using cvc::state_exec::detail::lock_home;

std::string fetch_py_error() {
  if (!PyErr_Occurred())
    return "unknown error";
  PyObject *type = nullptr, *val = nullptr, *tb = nullptr;
  PyErr_Fetch(&type, &val, &tb);
  PyErr_NormalizeException(&type, &val, &tb);
  std::string msg = "error";
  if (val) {
    PyObject *s = PyObject_Str(val);
    if (s) {
      const char *cs = PyUnicode_AsUTF8(s);
      if (cs)
        msg = cs;
      Py_DECREF(s);
    }
  }
  Py_XDECREF(type);
  Py_XDECREF(val);
  Py_XDECREF(tb);
  return msg;
}

// Best-effort: is `fn` an `async def` (a coroutine function)? Its code object carries the
// CO_COROUTINE flag. A plain async def is caught; a decorated/wrapped one may slip through. Used to
// steer an async def away from the sync/pool paths (where its un-awaited coroutine would marshal as
// a nonsense repr) and toward register_async_coro.
bool is_coroutine_function(PyObject *fn) {
  PyObject *code = PyObject_GetAttrString(fn, "__code__");
  if (code == nullptr) {
    PyErr_Clear();
    return false;
  }
  bool coro = false;
  if (PyObject *flags = PyObject_GetAttrString(code, "co_flags")) {
    coro = (PyLong_AsLong(flags) & 0x0080) != 0; // CO_COROUTINE
    Py_DECREF(flags);
  } else {
    PyErr_Clear();
  }
  Py_DECREF(code);
  return coro;
}

// INCREF a callable and wrap it in a shared_ptr whose deleter DECREFs under the
// GIL, so it is owned for as long as the holder lives and torn down safely from
// any thread.
std::shared_ptr<PyObject> own_callable(PyObject *callable) {
  Py_INCREF(callable);
  return std::shared_ptr<PyObject>(callable, [](PyObject *p) {
    PyGILState_STATE g = PyGILState_Ensure();
    Py_DECREF(p);
    PyGILState_Release(g);
  });
}

// The qualified name of an exception type: "module.QualName", or the bare name of a builtin.
std::string exception_type_name(PyObject *type) {
  std::string name;
  if (PyObject *qual = PyObject_GetAttrString(type, "__qualname__")) {
    if (const char *s = PyUnicode_AsUTF8(qual))
      name = s;
    Py_DECREF(qual);
  }
  if (PyObject *mod = PyObject_GetAttrString(type, "__module__")) {
    const char *m = PyUnicode_Check(mod) ? PyUnicode_AsUTF8(mod) : nullptr;
    if (m && std::string(m) != "builtins" && !name.empty())
      name = std::string(m) + "." + name;
    Py_DECREF(mod);
  }
  PyErr_Clear(); // a type without the attributes keeps what was found
  return name;
}

// The Python exception set now, taken (cleared) as the C++ error it becomes in the DSL: a
// python_exception (PythonError) holding it, its message prefixed with `what`.
python_exception take_py_exception(const std::string &what) {
  PyObject *type = nullptr, *val = nullptr, *tb = nullptr;
  PyErr_Fetch(&type, &val, &tb);
  PyErr_NormalizeException(&type, &val, &tb);
  if (val != nullptr && tb != nullptr)
    PyException_SetTraceback(val, tb);
  std::string msg = "error";
  if (val != nullptr) {
    if (PyObject *s = PyObject_Str(val)) {
      if (const char *cs = PyUnicode_AsUTF8(s))
        msg = cs;
      Py_DECREF(s);
    }
  }
  const std::string type_name = type != nullptr ? exception_type_name(type) : std::string();
  std::shared_ptr<PyObject> held = val != nullptr ? own_callable(val) : nullptr;
  PyErr_Clear();
  Py_XDECREF(type);
  Py_XDECREF(val);
  Py_XDECREF(tb);
  return python_exception(what + ": " + msg, type_name, std::move(held));
}

// IO-2c (docs/roadmap/ARIADNE_STDIO.md 5.2, 5.4, IO-Q10): Exec.run's stdin, stdout and stderr. A
// run binds its programs to three keys of its own (a closed stdin stays closed, IO-1), and a pump
// on run()'s thread, the GIL held, feeds stdin from the caller's source as the programs read it
// and writes what they print to the caller's streams: between slices, and before each registered
// function's call (call_python), so a program's print and the function's own print keep their
// order. The keys are released when run() returns.
struct run_stdio {
  run_stdio(scheduler_base &sched, stdio_pump::keys_t keys)
      : sched(sched), pump(sched, std::move(keys)) {}
  ~run_stdio() { Py_XDECREF(in_iter); } // the GIL is held: run() returns to Python

  scheduler_base &sched;
  stdio_pump pump;
  PyObject *in = nullptr;  // run()'s caller holds the three for the call; None is null here
  PyObject *out = nullptr; // null: sys.stdout at each write
  PyObject *err = nullptr; // null: sys.stderr at each write
  PyObject *in_iter = nullptr;
  int pid = -1;             // the run's program: once it has ended, stdin is asked no more
  std::deque<value_t> held; // read from `in`, not yet fed
  bool in_read = false;     // `in` has nothing more
  bool in_closed = false;
  bool writing = false;       // a stream's write is running (it may call back into Python)
  std::exception_ptr failure; // a stream or `in` raised: run() kills its program and raises it
};

// An Exec's run() whose output a function it registered writes out first (call_python), so a
// program's print and the function's own keep their order. The Exec holds it, and so does each
// function its register_fn makes. Not a thread_local: no process-wide state
// (tools/singleton_scan). Only the run's thread writes the run's output: a function called on
// another thread (a child in another group) finds `thread` isn't its own and never reads `now`,
// which only the run's thread touches.
struct run_output {
  run_stdio *now = nullptr;              // the run's, while it runs
  std::atomic<std::thread::id> thread{}; // the run's thread, while it runs
  run_stdio *mine() const { return thread.load() == std::this_thread::get_id() ? now : nullptr; }
};

bool payload_is_bytes(const value_t &msg) {
  if (std::holds_alternative<bytes_value>(msg.v))
    return true;
  if (const auto *d = std::get_if<dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == "payload")
        return std::holds_alternative<bytes_value>(v.v);
  return false;
}

// Text from a program as Python text: UTF-8, with any byte that isn't as a lone surrogate
// (surrogateescape), so it encodes back to the same bytes.
PyObject *py_text(const std::string &s) {
  return PyUnicode_DecodeUTF8(s.data(), static_cast<Py_ssize_t>(s.size()), "surrogateescape");
}

// Whether `o` is an instance of io.<base>.
bool io_instance(PyObject *o, const char *base) {
  PyObject *io = PyImport_ImportModule("io");
  if (io == nullptr) {
    PyErr_Clear();
    return false;
  }
  PyObject *cls = PyObject_GetAttrString(io, base);
  Py_DECREF(io);
  const int is = cls != nullptr ? PyObject_IsInstance(o, cls) : -1;
  Py_XDECREF(cls);
  if (is < 0)
    PyErr_Clear();
  return is > 0;
}

// Whether `o` is a binary stream (io.BufferedIOBase or io.RawIOBase: io.BytesIO,
// sys.stdout.buffer, a file opened 'wb'), whose write() takes bytes only.
bool binary_stream(PyObject *o) {
  return io_instance(o, "BufferedIOBase") || io_instance(o, "RawIOBase");
}

// `data` to a binary stream's `write`. A raw stream (io.RawIOBase: sys.stdout.buffer under
// python -u, a file opened with buffering=0) may take only part of a write and say how much, as a
// Windows console's does past about 32 KiB: the rest is written until all of it is. One that takes
// nothing (None: it would block) raises BlockingIOError, as a BufferedWriter over it would, rather
// than losing the message. False, the Python error set, when a write raised.
bool write_bytes(PyObject *stream, PyObject *write, const std::string &data) {
  const bool raw = io_instance(stream, "RawIOBase");
  std::size_t at = 0;
  for (;;) {
    PyObject *arg =
        PyBytes_FromStringAndSize(data.data() + at, static_cast<Py_ssize_t>(data.size() - at));
    PyObject *r = arg != nullptr ? PyObject_CallFunctionObjArgs(write, arg, nullptr) : nullptr;
    Py_XDECREF(arg);
    if (r == nullptr)
      return false;
    if (!raw || at == data.size()) {
      Py_DECREF(r);
      return true;
    }
    Py_ssize_t took = 0;
    if (r != Py_None) {
      took = PyNumber_AsSsize_t(r, PyExc_OverflowError); // as BufferedWriter reads it
      if (took == -1 && PyErr_Occurred()) {
        Py_DECREF(r);
        return false;
      }
    }
    Py_DECREF(r);
    const std::size_t left = data.size() - at;
    if (took < 0 || static_cast<std::size_t>(took) > left) {
      PyErr_Format(PyExc_OSError, "raw write() returned invalid length %zd (should be 0 to %zu)",
                   took, left);
      return false;
    }
    if (took == 0) {
      const std::string why = "a raw stream took " + std::to_string(at) + " of " +
                              std::to_string(data.size()) + " bytes and would block";
      if (PyObject *e = Py_BuildValue("(isn)", EAGAIN, why.c_str(), static_cast<Py_ssize_t>(at))) {
        PyErr_SetObject(PyExc_BlockingIOError, e);
        Py_DECREF(e);
      }
      return false;
    }
    at += static_cast<std::size_t>(took);
    if (at == data.size())
      return true;
  }
}

// One stdout or stderr message to `target`: a stream's write() (a bytes message to its .buffer
// where it has one, after flushing its text; every message as its bytes to a binary stream), or a
// callable's call. False, the Python error set, when it raised. The caller holds `target`.
bool write_py(PyObject *target, const value_t &msg, bool binary) {
  const std::string data = stdio_payload(msg);
  const bool bytes = payload_is_bytes(msg);
  PyObject *write = PyObject_GetAttrString(target, "write");
  if (write != nullptr && binary) {
    const bool ok = write_bytes(target, write, data);
    Py_DECREF(write);
    return ok;
  }
  if (write == nullptr) {
    PyErr_Clear();
    PyObject *arg =
        bytes ? PyBytes_FromStringAndSize(data.data(), static_cast<Py_ssize_t>(data.size()))
              : py_text(data);
    if (arg == nullptr)
      return false;
    PyObject *r = PyObject_CallFunctionObjArgs(target, arg, nullptr);
    Py_DECREF(arg);
    Py_XDECREF(r);
    return r != nullptr;
  }
  if (bytes) {
    if (PyObject *buffer = PyObject_GetAttrString(target, "buffer")) {
      PyObject *bwrite = PyObject_GetAttrString(buffer, "write");
      if (bwrite != nullptr) {
        Py_DECREF(write);
        if (PyObject *f = PyObject_CallMethod(target, "flush", nullptr))
          Py_DECREF(f); // its text first, so the two keep their order
        else
          PyErr_Clear();
        const bool ok = write_bytes(buffer, bwrite, data); // raw under python -u
        Py_DECREF(bwrite);
        Py_DECREF(buffer);
        return ok;
      }
      Py_DECREF(buffer);
    }
    PyErr_Clear(); // no .buffer (a StringIO, a notebook's stream): the bytes as text
  }
  PyObject *arg = py_text(data);
  PyObject *r = arg != nullptr ? PyObject_CallFunctionObjArgs(write, arg, nullptr) : nullptr;
  Py_XDECREF(arg);
  Py_DECREF(write);
  Py_XDECREF(r);
  return r != nullptr;
}

// Write out what the run's programs printed, stdout then stderr. True when anything was taken.
// A stream that raises keeps its exception for run(), and its channel closes `error`, so a print
// after it raises in the program until run() ends it.
bool write_run_output(run_stdio &s) {
  if (s.writing)
    return false; // a stream's write called a registered function: no nested write
  s.writing = true;
  bool moved = false;
  for (const stdio_name n : {stdio_name::out, stdio_name::err}) {
    while (s.pump.pending(n)) {
      const std::vector<value_t> msgs = s.pump.drain(n, kStdioCapacityBytes);
      moved = true;
      PyObject *target = n == stdio_name::out ? s.out : s.err;
      if (target == nullptr)
        target = PySys_GetObject(n == stdio_name::out ? "stdout" : "stderr"); // borrowed
      if (s.failure || target == nullptr || target == Py_None) {
        s.pump.note_lost(msgs.size()); // nowhere to write them (pythonw has no sys.stdout)
        continue;
      }
      // Held for the batch: a write() may rebind sys.stdout, dropping the stream's last other
      // reference.
      Py_INCREF(target);
      const bool binary = !PyCallable_Check(target) && binary_stream(target);
      for (const value_t &m : msgs)
        if (!write_py(target, m, binary)) {
          const char *who = n == stdio_name::out ? "Exec.run: stdout" : "Exec.run: stderr";
          s.failure = std::make_exception_ptr(take_py_exception(who));
          s.pump.close_out(n, "error", std::string(who) + " raised");
          break;
        }
      Py_DECREF(target);
    }
  }
  s.writing = false;
  return moved;
}

// A stdin item as a message: a str's UTF-8 (surrogateescape), bytes as bytes. False, a TypeError
// set, for anything else.
bool stdin_item(PyObject *item, std::deque<value_t> &held) {
  if (PyUnicode_Check(item)) {
    PyObject *b = PyUnicode_AsEncodedString(item, "utf-8", "surrogateescape");
    if (b == nullptr)
      return false;
    held.push_back(value_t(std::string(PyBytes_AS_STRING(b), PyBytes_GET_SIZE(b))));
    Py_DECREF(b);
    return true;
  }
  if (PyBytes_Check(item) || PyByteArray_Check(item)) {
    const char *p = PyBytes_Check(item) ? PyBytes_AS_STRING(item) : PyByteArray_AS_STRING(item);
    const Py_ssize_t n = PyBytes_Check(item) ? PyBytes_GET_SIZE(item) : PyByteArray_GET_SIZE(item);
    held.push_back(make_bytes(std::string(p, static_cast<std::size_t>(n))));
    return true;
  }
  PyErr_Format(PyExc_TypeError, "Exec.run: stdin gave a %s; its items must be str or bytes",
               Py_TYPE(item)->tp_name);
  return false;
}

// Whether `in` is read an item at a time (an iterable, not a str or bytes): its next item may
// block (input(), a terminal, a queue), so it is asked only while a program waits on stdin.
bool stdin_is_iterable(const run_stdio &s) {
  return s.in != nullptr && !PyUnicode_Check(s.in) && !PyBytes_Check(s.in) &&
         !PyByteArray_Check(s.in);
}

// Read the next messages from `in`: all of a str or bytes at once (lines; 64 KiB chunks), or an
// iterable's next item, one at a time, so a generator (or input()) is asked only as the program
// reads.
void read_stdin(run_stdio &s) {
  if (s.in == nullptr) {
    s.in_read = true; // no input: read-line gives nil
    return;
  }
  if (PyUnicode_Check(s.in)) {
    PyObject *b = PyUnicode_AsEncodedString(s.in, "utf-8", "surrogateescape");
    if (b == nullptr) {
      s.failure = std::make_exception_ptr(take_py_exception("Exec.run: stdin"));
      return;
    }
    const std::string_view all(PyBytes_AS_STRING(b), static_cast<std::size_t>(PyBytes_GET_SIZE(b)));
    std::size_t at = 0;
    while (at < all.size()) {
      std::size_t end = all.find('\n', at);
      end = end == std::string_view::npos ? all.size() : end + 1;
      if (end - at > kStdioCapacityBytes) {
        // A longer line is cut, as an edge cuts it, but between characters: the text is a str's,
        // so each piece stays text a strict stream can write.
        end = at + kStdioCapacityBytes;
        for (int back = 0; back < 3 && (static_cast<unsigned char>(all[end]) & 0xC0) == 0x80;
             ++back)
          --end;
      }
      s.held.push_back(value_t(std::string(all.substr(at, end - at))));
      at = end;
    }
    Py_DECREF(b);
    s.in_read = true;
    return;
  }
  if (PyBytes_Check(s.in) || PyByteArray_Check(s.in)) {
    const char *p = PyBytes_Check(s.in) ? PyBytes_AS_STRING(s.in) : PyByteArray_AS_STRING(s.in);
    const auto n = static_cast<std::size_t>(PyBytes_Check(s.in) ? PyBytes_GET_SIZE(s.in)
                                                                : PyByteArray_GET_SIZE(s.in));
    for (std::size_t at = 0; at < n; at += kStdioCapacityBytes)
      s.held.push_back(make_bytes(std::string(p + at, std::min(kStdioCapacityBytes, n - at))));
    s.in_read = true;
    return;
  }
  if (s.in_iter == nullptr && (s.in_iter = PyObject_GetIter(s.in)) == nullptr) {
    s.failure = std::make_exception_ptr(take_py_exception("Exec.run: stdin"));
    return;
  }
  PyObject *item = PyIter_Next(s.in_iter);
  if (item == nullptr) {
    if (PyErr_Occurred())
      s.failure = std::make_exception_ptr(take_py_exception("Exec.run: stdin"));
    else
      s.in_read = true;
    return;
  }
  const bool ok = stdin_item(item, s.held);
  Py_DECREF(item);
  if (!ok)
    s.failure = std::make_exception_ptr(take_py_exception("Exec.run: stdin"));
}

// Whether the run's program has ended: its stdin is asked no more.
bool run_program_ended(const run_stdio &s) {
  if (s.pid < 0)
    return false;
  const std::optional<process_info> info = s.sched.get_process_info(s.pid);
  return !info || is_finished(info->status);
}

// One pass of the pump: the output written, then stdin read and fed while a program uses it and it
// has room. The output goes first, so a prompt reaches its stream before stdin is asked for the
// answer (a driver that waits for the prompt before it answers would wait for good). True when
// anything moved.
bool pump_run_stdio(run_stdio &s) {
  bool moved = write_run_output(s);
  if (!s.in_closed && !s.failure && !run_program_ended(s) && s.pump.stdin_used()) {
    if (s.sched.channel_closed(s.pump.key(stdio_name::in)) != nullptr) {
      s.in_closed = true; // a program closed its stdin: read no more
      s.held.clear();
    } else {
      // The next message is read only once stdin holds none for the program, and an iterable's
      // next item only while a process waits on stdin (never ahead of a read, never after the
      // last one).
      if (s.held.empty() && !s.in_read && !s.pump.pending(stdio_name::in) &&
          (!stdin_is_iterable(s) ||
           s.sched.get_channel_stats(s.pump.key(stdio_name::in)).receivers > 0))
        read_stdin(s);
      if (!s.held.empty() && s.pump.feed(s.held) > 0)
        moved = true;
      if (s.held.empty() && s.in_read && !s.failure) {
        s.pump.end_stdin();
        s.in_closed = true;
        moved = true;
      }
    }
  }
  return moved;
}

// Whether `o` can take a program's output: a stream with write(), or a callable.
bool can_write_to(PyObject *o) {
  if (PyCallable_Check(o))
    return true;
  PyObject *w = PyObject_GetAttrString(o, "write");
  if (w == nullptr) {
    PyErr_Clear();
    return false;
  }
  Py_DECREF(w);
  return true;
}

// Call the held Python callable with `args`, ACQUIRING THE GIL for the duration.
// Safe from ANY thread (the scheduler thread for a sync fn, a pool worker for an
// async fn): PyGILState_Ensure creates/binds a thread state and blocks until the
// GIL is free, so the only rule is that whoever is idle-waiting for this worker
// must have released the GIL (run()'s pump does). A Python exception becomes a
// python_exception (a PythonError in the DSL, docs/STATE_EXEC_EXCEPTIONS.md),
// its message prefixed with `what`. With `want_result` false the return value
// is ignored (an on_complete callback, whose exception stays a runtime_error
// thrown from the scheduler call) and nil returned. For an async function's kernel,
// `call` is its call: the wait for the GIL isn't charged as its run time (3.8), and with
// `with_call` the callable gets its pycvc.async_call handle before the arguments.
value_t call_python(const std::shared_ptr<PyObject> &holder, std::span<const value_t> args,
                    const std::string &what, bool want_result = true, async_call *call = nullptr,
                    bool with_call = false, exec_context *ctx = nullptr, bool with_context = false,
                    const run_output *run_out = nullptr) {
  const auto wait_start = std::chrono::steady_clock::now();
  PyGILState_STATE gil = PyGILState_Ensure();
  if (call != nullptr)
    call->add_wait(
        std::chrono::duration<double>(std::chrono::steady_clock::now() - wait_start).count());
  else if (run_stdio *s = run_out != nullptr ? run_out->mine() : nullptr)
    write_run_output(*s); // IO-2c: the program's prints before the function's own
  PyObject *pyargs = values_to_py_tuple(args); // nullptr (error set) if an arg can't convert
  // The context handle given to a with_context callable: it holds `ctx` until the call returns.
  std::shared_ptr<call_context> context;
  if (pyargs != nullptr && ((with_call && call != nullptr) || with_context)) {
    // (handle, *args): the kernel's call, or the native call's context
    PyObject *handle = nullptr;
    if (with_call && call != nullptr) {
      handle = async_call_to_py(call->shared_from_this());
    } else {
      context = std::make_shared<call_context>(call_context{ctx});
      handle = call_context_to_py(context);
    }
    const Py_ssize_t n = PyTuple_GET_SIZE(pyargs);
    PyObject *with = handle != nullptr ? PyTuple_New(n + 1) : nullptr;
    if (with != nullptr) {
      PyTuple_SET_ITEM(with, 0, handle);
      for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject *item = PyTuple_GET_ITEM(pyargs, i);
        Py_INCREF(item);
        PyTuple_SET_ITEM(with, i + 1, item);
      }
    } else {
      Py_XDECREF(handle);
    }
    Py_DECREF(pyargs);
    pyargs = with;
  }
  PyObject *res = pyargs ? PyObject_CallObject(holder.get(), pyargs) : nullptr;
  Py_XDECREF(pyargs);
  if (context)
    context->ctx = nullptr; // the call is over: a handle Python kept holds no context
  if (res == nullptr) {
    if (!want_result) {
      std::string msg = fetch_py_error();
      PyGILState_Release(gil);
      throw std::runtime_error(what + ": " + msg);
    }
    python_exception error = take_py_exception(what);
    PyGILState_Release(gil);
    throw error;
  }
  value_t out;
  // strict: e.g. a set or non-str dict key fails
  const bool converted = !want_result || py_to_value(res, out);
  Py_DECREF(res);
  if (!converted) {
    std::string msg = fetch_py_error();
    PyGILState_Release(gil);
    throw std::runtime_error(what + " returned an unconvertible value: " + msg);
  }
  PyGILState_Release(gil);
  return out;
}

std::string render_result(const value_t &v) {
  if (const auto *s = std::get_if<std::string>(&v.v))
    return *s;
  if (v.is_nil())
    return "";
  return to_string(v);
}

// The C++ error a Python exception object `exc` (not the one set now) becomes in the DSL: a
// python_exception (PythonError) holding it, its message prefixed with `what`. The GIL is held.
std::exception_ptr python_error_of(PyObject *exc, const std::string &what) {
  std::string msg = "error";
  if (PyObject *s = PyObject_Str(exc)) {
    if (const char *cs = PyUnicode_AsUTF8(s))
      msg = cs;
    Py_DECREF(s);
  }
  PyErr_Clear();
  return std::make_exception_ptr(python_exception(
      what + ": " + msg, exception_type_name(reinterpret_cast<PyObject *>(Py_TYPE(exc))),
      own_callable(exc)));
}

// Settle an external call (a coroutine's) with what it raised and post its outcome.
void fail_external(async_host &host, const std::shared_ptr<async_call> &call,
                   std::exception_ptr error) {
  call->settle({}, std::move(error));
  host.finish(call);
}

// A coroutine an async coroutine function's call is waiting for: its asyncio.Task (owned) and
// the call it settles.
struct pending_coro {
  PyObject *task;
  std::shared_ptr<async_call> call;
};

// Step the Exec's asyncio loop for a BOUNDED wall-time slice, then settle every completed
// coroutine's call with its result (or its exception, which the call raises at its call site) and
// post it to the parked DSL process. Runs on the run() thread with the GIL held; a no-op when no
// coroutine is pending, so a coro-free Exec pays nothing. Each Task is DECREF'd when collected.
// Returns whether the slice waited: whether asyncio blocked in its selector (until the stop timer,
// or I/O) for most of it. Where its clock is fine (Linux, macOS, Windows on Python 3.13+) it does.
// Where the clock is coarse (Windows before 3.13: ~15.6 ms), asyncio runs a timer due within that
// resolution at once, the stop timer included, and the slice returns without waiting.
bool drive_coros(PyObject *loop, std::vector<pending_coro> &pending, async_host &host,
                 double budget_secs) {
  if (loop == nullptr || pending.empty())
    return false;
  using clock = std::chrono::steady_clock;
  bool waited = false;
  // Step the loop until a call_later(budget) stops it: ready coroutine steps + timers/IO due within
  // the slice advance, then control returns to the DSL pump. Public asyncio API only. NOTE: the
  // slice is COOPERATIVE — asyncio cannot preempt a running coroutine step, so the budget is
  // honored only at the coroutine's await points. A coroutine that never awaits (CPU-bound work, an
  // accidental (while True) with no await) holds this thread inside run_forever and wedges the
  // whole pump — put blocking/CPU work in register_async_fn (the pool), not register_async_coro.
  bool step_failed = true;
  if (PyObject *stop = PyObject_GetAttrString(loop, "stop")) {
    PyObject *h = PyObject_CallMethod(loop, "call_later", "dO", budget_secs, stop);
    Py_DECREF(stop);
    if (h != nullptr) {
      Py_DECREF(h);
      // run_forever ONLY when a stop timer is armed — otherwise it would never return.
      const clock::time_point from = clock::now();
      if (PyObject *r = PyObject_CallMethod(loop, "run_forever", nullptr)) {
        Py_DECREF(r);
        step_failed = false;
        waited = clock::now() - from >= std::chrono::duration<double>(0.5 * budget_secs);
      }
    }
  }
  if (step_failed) {
    // The loop cannot be stepped (call_later/run_forever/getattr failed): the pending coroutines
    // can never advance, so fail them all rather than clearing the error and spinning an unkillable
    // pump.
    const std::string msg = "python coro: event loop step failed: " + fetch_py_error();
    for (pending_coro &pc : pending) {
      fail_external(host, pc.call, std::make_exception_ptr(std::runtime_error(msg)));
      Py_DECREF(pc.task);
    }
    pending.clear();
    return false;
  }
  PyErr_Clear(); // a stray (already-handled) error from stepping must not leak into the next call
  for (auto it = pending.begin(); it != pending.end();) {
    PyObject *task = it->task;
    PyObject *done_obj = PyObject_CallMethod(task, "done", nullptr);
    const bool done = done_obj != nullptr && PyObject_IsTrue(done_obj) == 1;
    Py_XDECREF(done_obj);
    if (!done) {
      ++it;
      continue;
    }
    const std::string what = "python coro fn '" + it->call->function_name() + "'";
    PyObject *exc = PyObject_CallMethod(task, "exception", nullptr); // None if it returned normally
    if (exc == nullptr) {
      fail_external(host, it->call, std::make_exception_ptr(take_py_exception(what)));
    } else if (exc == Py_None) {
      Py_DECREF(exc);
      PyObject *res = PyObject_CallMethod(task, "result", nullptr);
      value_t converted;
      if (res != nullptr && py_to_value(res, converted)) {
        it->call->settle(std::move(converted), nullptr);
        host.finish(it->call);
      } else {
        fail_external(host, it->call,
                      std::make_exception_ptr(std::runtime_error(
                          what + " returned an unconvertible value: " + fetch_py_error())));
      }
      Py_XDECREF(res);
    } else {
      fail_external(host, it->call, python_error_of(exc, what));
      Py_DECREF(exc);
    }
    Py_DECREF(task);
    it = pending.erase(it);
  }
  return waited;
}

// Wait until no kernel of `host` is queued or running, WITH THE GIL RELEASED so a kernel calling
// into Python can finish. The caller holds the GIL (run()/~Exec do).
void wait_idle(async_host &host) {
  if (host.in_flight() == 0)
    return;
  Py_BEGIN_ALLOW_THREADS host.wait_idle();
  Py_END_ALLOW_THREADS
}

// Py_BEGIN_ALLOW_THREADS / Py_END_ALLOW_THREADS as a scope: the GIL is released for the scope's
// life and taken back however it ends, a C++ exception included (a sibling process's on_complete
// raising out of a step), so run()'s catch path quiesces and reaps holding the GIL.
class gil_released {
public:
  gil_released() : ts_(PyEval_SaveThread()) {}
  ~gil_released() { PyEval_RestoreThread(ts_); }
  gil_released(const gil_released &) = delete;
  gil_released &operator=(const gil_released &) = delete;

private:
  PyThreadState *ts_;
};

// A priority call (Exec.set_priority / get_priority, docs/STATE_EXEC_LOCKS.md 7.4) as plain C++
// data: what it asks, and its answer. The thread that answers it never builds a Python object;
// the caller does, once it no longer holds the control mutex and holds the GIL again.
struct priority_query {
  int pid = -1;
  std::optional<int> set_to;         // set_priority's priority; a get_priority when empty
  std::optional<priority_info> info; // get_priority's answer
  bool applied = false;              // set_priority's answer
  std::string error;                 // no answer could be had: the call raises RuntimeError
  bool done = false;
};

// Answer `q` from `sched`. The caller holds the Exec's control mutex and may touch the scheduler:
// it is the active run()'s thread, between steps, or no run() is active.
void answer(async_scheduler &sched, priority_query &q) noexcept {
  try {
    if (q.set_to)
      q.applied = sched.set_priority(q.pid, *q.set_to); // a host's change: unchecked
    else
      q.info = sched.get_priority(q.pid);
  } catch (const std::exception &e) {
    q.error = e.what();
  } catch (...) {
    q.error = "pycvc.Exec: the priority call failed";
  }
  q.done = true;
}

// The Exec (its ExecImpl's address) whose run() this thread is in, the innermost; null when none.
// Kept in Python's own per-thread state (PyThreadState_GetDict) under this key, as an int, so a
// Python function a run() calls on this thread sees it too. The GIL is held at every access.
constexpr const char *kRunningExecKey = "pycvc.running_exec";

const void *running_exec() {
  PyObject *d = PyThreadState_GetDict();
  PyObject *v = d != nullptr ? PyDict_GetItemString(d, kRunningExecKey) : nullptr; // borrowed
  return v != nullptr ? PyLong_AsVoidPtr(v) : nullptr;
}

// Make `impl` (null: none) this thread's running Exec. Leaves a Python error that was pending as it
// was.
void set_running_exec(const void *impl) {
  PyObject *d = PyThreadState_GetDict();
  if (d == nullptr)
    return;
  PyObject *type = nullptr, *value = nullptr, *traceback = nullptr;
  PyErr_Fetch(&type, &value, &traceback);
  if (impl == nullptr) {
    if (PyDict_GetItemString(d, kRunningExecKey) != nullptr)
      PyDict_DelItemString(d, kRunningExecKey);
  } else if (PyObject *v = PyLong_FromVoidPtr(const_cast<void *>(impl))) {
    PyDict_SetItemString(d, kRunningExecKey, v);
    Py_DECREF(v);
  }
  PyErr_Clear();
  PyErr_Restore(type, value, traceback);
}

// Step (1) of a priority call: from a thread running another Exec's run(), raise at once, with the
// GIL held and no mutex taken. A call that waited there would hold that run() up, and the other
// Exec's run() could be waiting for this one.
void check_not_in_other_run(const void *impl) {
  const void *running = running_exec();
  if (running != nullptr && running != impl)
    throw std::runtime_error("Exec.run is active on another thread");
}

// The Exec calls that are the pump thread's (S1-Q4, td 4.12): they change its scheduler or the
// natives its programs share, or read what its steps change, so while another thread pumps the
// scheduler (its run(), or a raw call's) they raise instead of racing it.
void check_pump_thread(const async_scheduler &sched) {
  if (sched.pumped_elsewhere())
    throw std::runtime_error(kPumpedElsewhereError);
}

// CVC_PYCVC_TEST_QUIESCE_DELAY_MS, for PR-8's test only: milliseconds run() sleeps, holding the
// GIL, between its quiesce and its reap's lock. 0 when unset or not a positive number.
int test_quiesce_delay_ms() {
  const char *v = std::getenv("CVC_PYCVC_TEST_QUIESCE_DELAY_MS");
  if (v == nullptr)
    return 0;
  char *end = nullptr;
  const long ms = std::strtol(v, &end, 10);
  return end != v && ms > 0 ? static_cast<int>(std::min(ms, 60000L)) : 0;
}

std::optional<scheduling_policy> policy_named(const std::string &name) {
  if (name == "round_robin")
    return scheduling_policy::round_robin;
  if (name == "priority")
    return scheduling_policy::priority;
  if (name == "priority_rr")
    return scheduling_policy::priority_rr;
  return std::nullopt;
}

// The policy an Exec's scheduler is built with (docs/STATE_EXEC_LOCKS.md 7.3, 7.4): None reads
// state_exec.policy under `root`, logging an unknown value to `app`'s log and using round_robin, as
// app::exec_scheduler() does; a pycvc.scheduling_policy member or its name is that policy. Anything
// else throws std::invalid_argument (ValueError). The GIL is held.
scheduling_policy exec_policy(PyObject *policy, cvc::state &root, cvc::app &app) {
  if (policy == nullptr || policy == Py_None) {
    bool unknown = false;
    const scheduling_policy p = policy_from_state(root, scheduling_policy::round_robin, &unknown);
    if (unknown) {
      // Read with the node held, as the schedulers read their settings (R0-mid).
      const std::optional<std::string> value =
          cvc::state_exec::detail::setting_value(root, "state_exec.policy");
      app.log(1, "pycvc.Exec: state_exec.policy: unknown value '" + value.value_or(std::string()) +
                     "' (round_robin, priority or priority_rr); using round_robin");
    }
    return p;
  }
  std::optional<scheduling_policy> chosen;
  std::string got;
  PyObject *type = scheduling_policy_type();
  const int is_member = type != nullptr ? PyObject_IsInstance(policy, type) : 0;
  Py_XDECREF(type);
  if (is_member == 1) {
    // A member's name is its C++ name.
    if (PyObject *name = PyObject_GetAttrString(policy, "name")) {
      if (const char *s = PyUnicode_Check(name) ? PyUnicode_AsUTF8(name) : nullptr)
        chosen = policy_named(s);
      Py_DECREF(name);
    }
  } else if (PyUnicode_Check(policy)) {
    if (const char *s = PyUnicode_AsUTF8(policy)) {
      got = std::string(" '") + s + "'";
      chosen = policy_named(s);
    }
  } else {
    got = std::string(" (") + Py_TYPE(policy)->tp_name + ")";
  }
  PyErr_Clear(); // a lookup that failed above is the ValueError below
  if (!chosen)
    throw std::invalid_argument("pycvc.Exec: policy must be None, a pycvc.scheduling_policy or its "
                                "name (round_robin, priority, priority_rr), not" +
                                (got.empty() ? std::string(" that") : got));
  return *chosen;
}

// The absolute key of the lock a process waits for, from its waiting_on ("lock /<key>", design
// 5.10), or nullopt when it waits for none.
std::optional<std::string> lock_waited_for(const process_info &info) {
  static constexpr std::string_view tag = "lock /";
  if (!info.waiting_on || std::string_view(*info.waiting_on).substr(0, tag.size()) != tag)
    return std::nullopt;
  return info.waiting_on->substr(tag.size());
}

// run()'s idle rule for the lock waits of an Exec's processes (docs/STATE_EXEC_LOCKS.md 9.2: a
// lock wait of any of them counts, not only run()'s own): of the processes they ultimately wait
// for (blocking_sinks, protocol 4.13) that are on another home, the latest of their homes'
// progress within `idle_timeout` of `now`; nullopt when there is none. One search from all of
// `pids` at once, under one hold of the manager's mutex. Each sink comes with its home's progress,
// loaded under that mutex, so no other home is reached here. A sink on this home counts only
// through run()'s own test, never because this run() pumps it (LT-8b).
std::optional<std::chrono::steady_clock::time_point>
progress_waited_for(const lock_home &home, std::span<const int> pids, double idle_timeout,
                    std::chrono::steady_clock::time_point now) {
  using clock = std::chrono::steady_clock;
  std::optional<clock::time_point> latest;
  for (const auto &[sink, ticks] : home.blocking_sinks(pids)) {
    if (sink.home == home.id())
      continue;
    const clock::time_point progress{clock::duration(ticks)};
    if (std::chrono::duration<double>(now - progress).count() <= idle_timeout)
      latest = std::max(latest.value_or(progress), progress);
  }
  return latest;
}

// A lock wait to name in a kill's message (pid and absolute key): run()'s own (`root`), else one
// of the other lock waiters', or nullopt. Read only for a kill.
std::optional<std::pair<int, std::string>> lock_wait_named(const async_scheduler &sched,
                                                           const process_info &root,
                                                           std::span<const int> waiters) {
  if (std::optional<std::string> key = lock_waited_for(root))
    return std::make_pair(root.pid, std::move(*key));
  for (int pid : waiters)
    if (const std::optional<process_info> info = sched.get_process_info(pid))
      if (std::optional<std::string> key = lock_waited_for(*info))
        return std::make_pair(pid, std::move(*key));
  return std::nullopt;
}

// A lock-query answer as the DSL's (lock-query) builds it (lock_intrinsics.cpp), its keys shown
// under `root` (protocol 5.10). Plain C++ values: Exec::lock_query converts them once it holds the
// GIL again.
value_t lock_query_value(const lock_query_result &r, std::string_view root) {
  const auto mode = [](lock_mode m) {
    return value_t(std::string(m == lock_mode::exclusive ? "exclusive" : "shared"));
  };
  std::vector<value_t> held;
  for (const lock_info &i : r.held) {
    std::vector<value_t> pids;
    for (int pid : i.pids)
      pids.emplace_back(static_cast<int64_t>(pid));
    held.push_back(make_dict(
        {{"key", value_t(lock_home::show(i.key, root))},
         {"mode", mode(i.mode)},
         {"pids", make_list(std::move(pids))},
         {"count", value_t(static_cast<int64_t>(i.count))},
         {"generation", i.generation ? value_t(static_cast<int64_t>(*i.generation)) : nil_value()},
         {"abandoned", value_t(i.abandoned)}}));
  }
  std::vector<value_t> waiting;
  for (const lock_waiter_info &w : r.waiting) {
    // A string for one key, a list for several.
    value_t key;
    if (w.keys.size() == 1) {
      key = value_t(lock_home::show(w.keys[0], root));
    } else {
      std::vector<value_t> keys;
      for (const std::string &k : w.keys)
        keys.emplace_back(lock_home::show(k, root));
      key = make_list(std::move(keys));
    }
    waiting.push_back(
        make_dict({{"key", std::move(key)},
                   {"mode", mode(w.mode)},
                   {"pid", w.pid ? value_t(static_cast<int64_t>(*w.pid)) : nil_value()}}));
  }
  return make_dict(
      {{"held", make_list(std::move(held))}, {"waiting", make_list(std::move(waiting))}});
}

// What a pooled Exec's spawn-isolated children are made from (S3-Q13): the frozen builtins and the
// functions registered on the Exec, in registration order (a sync one as its native, an async one
// as its marshal), so a function registered after the set was made reaches the next children too.
// register_fn and register_async_fn append, outside a batch (ExecPool's claim); the children's
// contexts are made inside one, on the parents' threads (spawn_set's place), never both at once.
struct child_natives {
  struct registered {
    std::string name;
    native_fn sync;        // a register_fn's
    async_marshal marshal; // a register_async_fn's, when `sync` is empty
  };
  environment_ptr base;
  std::vector<registered> fns;
};

// A spawn-isolated child's context in a pooled Exec's spawn set (S3-Q13; spawn_set::options::
// context), made on `view` (the parent's context with the target group's sched, host and tracker):
// a fresh intrinsics_context with those, the parent's root, chroot, identity and lock fields, the
// intrinsics registered against it over the frozen builtins, then the Exec's registered functions:
// the sync ones as they are (they take the GIL per call and capture no scheduler, host or context:
// python_native_fn), the async ones through the per-call form, so their kernels post to the host
// the context names, the child's group's. Its own spawn_context is this again, so a plain spawn's
// grandchild gets one too. The child's process keeps the context alive; never movable in Stage 3
// (S3-Q5: the Python natives are bound to the Exec).
spawn_setup spawn_child_of(const std::shared_ptr<const child_natives> &from,
                           const intrinsics_context &view) {
  auto child = std::make_shared<intrinsics_context>();
  child->sched = view.sched;
  child->host = view.host;
  child->tracker = view.tracker;
  child->root = view.root;
  child->root_pins = view.root_pins;
  child->root_path = view.root_path;
  child->uid = view.uid;
  child->cluster_id = view.cluster_id;
  child->node_id = view.node_id;
  child->channels = view.channels;
  child->document = view.document;
  child->lock_default_timeout = view.lock_default_timeout;
  child->lock_wait_allowed = view.lock_wait_allowed;
  child->spawn_context = [from](const intrinsics_context &parent) {
    return spawn_child_of(from, parent);
  };
  // A placeholder, as make_spawn_context's: the intrinsics act for the running process.
  child->proc = make_process();
  child->pid = -1;
  environment_ptr env = environment::extend(from->base);
  register_intrinsics(env, child.get());
  for (const child_natives::registered &f : from->fns) {
    if (f.sync)
      builtins::register_fn(env, f.name, f.sync);
    else
      cvc::state_exec::register_async_fn(env, child.get(), f.name, f.marshal);
  }
  return spawn_setup{std::move(env), std::move(child), {}, false};
}

// python_native_fn's function; with `out`, an Exec's (register_fn), which writes out the Exec's
// run's output before each call.
native_fn make_python_native_fn(const std::string &who, const std::string &name, PyObject *callable,
                                bool with_context, std::shared_ptr<const run_output> out) {
  if (callable == nullptr || !PyCallable_Check(callable))
    throw std::invalid_argument(who + ": '" + name + "' is not callable");
  if (is_coroutine_function(callable))
    throw std::invalid_argument(who + ": '" + name +
                                "' is an async def — use Exec.register_async_coro");
  std::shared_ptr<PyObject> holder = own_callable(callable);
  const std::string what = "python DSL fn '" + name + "'";
  return [what, holder, with_context, out = std::move(out)](call_args args) -> value_t {
    return call_python(holder, args, what, true, nullptr, false, args.context(), with_context,
                       out.get());
  };
}
} // namespace

// A SYNCHRONOUS DSL native_fn: it runs inline on the thread stepping the scheduler (Exec::run's,
// or the caller of a wrapped scheduler's run/step, which release the GIL; call_python retakes it).
native_fn python_native_fn(const std::string &who, const std::string &name, PyObject *callable,
                           bool with_context) {
  return make_python_native_fn(who, name, callable, with_context, nullptr);
}

void python_on_complete::operator()(value_t result) const {
  call_python(callable, std::span<const value_t>(&result, 1), "python on_complete",
              /*want_result=*/false);
}

async_marshal python_async_marshal(const std::string &who, const std::string &name,
                                   PyObject *callable, bool with_call) {
  if (callable == nullptr || !PyCallable_Check(callable))
    throw std::invalid_argument(who + ": '" + name + "' is not callable");
  if (is_coroutine_function(callable))
    throw std::invalid_argument(who + ": '" + name +
                                "' is an async def — use register_async_coro (register_async_fn is "
                                "for a blocking callable run on an executor thread)");
  std::shared_ptr<PyObject> holder = own_callable(callable);
  const std::string what = "python DSL fn '" + name + "'";
  // The arguments are private copies already (register_async_fn copies lists and dicts), so the
  // kernel keeps them; it converts them to Python on its own thread, with the GIL.
  return [holder, what, with_call](std::span<const value_t> args) -> async_kernel {
    return [holder, what, with_call,
            argv = std::vector<value_t>(args.begin(), args.end())](async_call &call) -> value_t {
      return call_python(holder, argv, what, true, &call, with_call);
    };
  };
}

python_on_complete make_python_on_complete(PyObject *callable) {
  if (callable == nullptr || !PyCallable_Check(callable))
    throw std::invalid_argument("pycvc: on_complete is not callable");
  return python_on_complete{own_callable(callable)};
}

std::shared_ptr<PyObject> python_ref(PyObject *o) { return own_callable(o); }

// Owns everything an evaluation needs. The intrinsics capture &ictx (a raw
// pointer), so ictx must outlive any run — holding it here (Exec-lifetime)
// satisfies that. Mirrors the C++ tests' make_exec_env().
struct Exec::ExecImpl {
  // A plain Exec: a scheduler of its own, with its own registry and random stream.
  explicit ExecImpl(scheduling_policy policy)
      : registry(make_cycle_registry()), own_sched(std::in_place, policy), sched(*own_sched) {
    sched.set_cycle_registry(registry.get());
    sched.set_random_stream(&random);
  }
  // A pooled Exec (ExecPool): an exec_group's scheduler, which binds the group's registry and
  // stream.
  explicit ExecImpl(std::unique_ptr<exec_group> g) : group(std::move(g)), sched(group->sched()) {}
  // The spawn context holds `natives`: let it go with them, before a pooled Exec's group.
  ~ExecImpl() { ictx.spawn_context = nullptr; }

  std::shared_ptr<cvc::app> app; // co-own so root/ictx stay valid for our lifetime
  cvc::state *root = nullptr;
  // A plain Exec is its own group 0 (S1.12, td 4.7, 4.10): its scheduler binds this registry and
  // random stream itself whichever thread drives it. Before `own_sched`, `env` and `natives`, so
  // the registry is collected and freed after them; after `app`, whose tree what it frees may pin.
  // A pooled Exec's are its group's (null and unused here).
  cycle_registry_ptr registry;
  random_stream random;
  // A plain Exec's PRIVATE async_scheduler (NOT the app-wide one): it supports park/await +
  // cross-thread delivery, and isolating it means a pycvc program never races an Ariadne Runtime
  // (or another Exec) driving a shared scheduler, and its finished processes die with the Exec. An
  // async fn offloaded to the compute pool posts back to THIS scheduler (register_async_fn passes
  // it), so the parked program resumes here.
  std::optional<async_scheduler> own_sched;
  intrinsics_context ictx;
  // A pooled Exec's group (S1.12), which owns its scheduler, async host, registry and stream.
  // After `ictx` and before `natives` and `env`: the group's teardown kills and reaps its
  // processes while the context they point into is here, and its registry is collected once the
  // Exec's environments are gone.
  std::unique_ptr<exec_group> group;
  async_scheduler &sched; // *own_sched, or the group's
  process_ptr host_proc;
  // The builtins, the intrinsics and the registered functions; `env` extends it with the
  // programs' top-level definitions, which persist across run(). A spawned child extends `natives`
  // too, so it calls the registered functions but not the parent's definitions (td 4.15).
  environment_ptr natives;
  environment_ptr env;
  // The async host of this Exec's async functions (docs/STATE_EXEC_EXCEPTIONS.md 3): kernels run
  // on the app's background task pool and post back to `sched`. A plain Exec's own (after
  // `own_sched`, so it goes first), or its group's; ~Exec shuts it down first, with the GIL
  // released.
  std::unique_ptr<cvc::state_exec::async_host> own_host;
  cvc::state_exec::async_host *host = nullptr;
  // Coroutine support (register_async_coro): a private asyncio loop (lazily created; owned) and the
  // coroutines in flight, which the pump steps + collects. Touched only on the run() thread (the
  // verb during sync_run + drive_coros after), so no lock needed.
  PyObject *loop = nullptr;
  std::vector<pending_coro> pending_coros;
  // Re-entrancy guard: a registered fn/coro (or a kernel, or another thread) must not call back
  // into run(). run() tests and sets it at entry, and its RunGuard clears it last, both under
  // control_mutex, so a second run() raises even while the first quiesces.
  bool running = false;
  // How long run() waits while its program is parked with nothing pending (Exec's idle_timeout),
  // and the test-only quiesce delay (CVC_PYCVC_TEST_QUIESCE_DELAY_MS, read at construction).
  double idle_timeout = 60.0;
  int test_quiesce_delay_ms = 0;
  // The runs so far, which name each run's stdin, stdout and stderr keys (IO-2c).
  std::uint64_t stdio_runs = 0;
  // The active run()'s output, which register_fn's functions write out before their own (IO-2c).
  std::shared_ptr<run_output> run_out = std::make_shared<run_output>();

  // The priority calls (docs/STATE_EXEC_LOCKS.md 7.4). control_mutex stands in for the pump
  // token: the scheduler is touched only by the thread of the active run() or, with none active,
  // by a holder of the mutex and the GIL (the GIL is what Python's own calls on the scheduler,
  // Exec.scheduler()'s methods, hold). The scheduler's pump owner backs it (S1-Q4): run() holds
  // it until it returns, a direct call with no run() active while it holds the mutex, and Python's
  // own calls on the scheduler raise while another thread holds it. The GIL comes before the
  // mutex: every thread
  // takes the mutex with the GIL held (run() at entry, for its quiesce and its reaps, in RunGuard;
  // a priority call), and no thread ever waits for the GIL while it holds the mutex. Nothing under
  // the mutex runs Python or frees a Python object (reap() cancels its program's async calls
  // before it and frees the process after it), and a
  // priority call that waits for run() releases the GIL under the mutex and takes it back only
  // once the mutex is unlocked (priority_call).
  std::mutex control_mutex;
  std::condition_variable control_cv;
  // A run() is active: set before its first step, cleared by its quiesce. Not `running`, which
  // stays set through the quiesce.
  bool accepting_queries = false;
  std::thread::id run_thread; // the active run()'s thread
  // The active run()'s hold of the scheduler's pump owner (S1-Q4): taken with `running` and
  // released with it, as run() returns, both under control_mutex and on run()'s thread. Through
  // the quiesce, its wait for its kernels and its reap, a raw call from another thread raises as
  // it does during the run (R1-mid C-m3).
  std::optional<async_scheduler::pump_owner_scope> run_pump_owner;
  // The calls waiting for the active run() to answer them between steps.
  std::deque<std::shared_ptr<priority_query>> queries;

  // A pooled Exec's spawn set (S3-Q13; ExecPool's spawn_groups), with what its children are made
  // from; both null without one. Last, so the set goes first, before the group: its teardown kills
  // and reaps the children in its groups (~Exec shuts their hosts down first, the GIL released).
  std::shared_ptr<child_natives> child_fns;
  std::unique_ptr<cvc::spawn_set> spawns;

  // Answer every waiting call and wake its caller. control_mutex is held, on the active run()'s
  // thread between steps (the query a call posts runs this), or in the quiesce. Builds no PyObject.
  void answer_queries() {
    if (queries.empty())
      return;
    for (const std::shared_ptr<priority_query> &q : queries)
      answer(sched, *q);
    queries.clear();
    control_cv.notify_all();
  }

  // run()'s quiesce, on every exit path, after its last step and any kill and before it waits for
  // its kernels: no call is left waiting, and from now on a call acts directly, under the mutex.
  // run() keeps the pump owner until it returns (run_pump_owner).
  void quiesce() {
    std::lock_guard<std::mutex> lock(control_mutex);
    accepting_queries = false;
    answer_queries();
  }

  // run()'s reap of its program (both exit paths), under control_mutex, so a thread acting
  // directly during the quiesce never touches the process table while the reap erases from it.
  // The GIL is held, taken before the mutex. Nothing that can run Python happens under the
  // mutex, where a finalizer or a slot that released and retook the GIL, or called this Exec,
  // would deadlock: the program's async calls are cancelled first (their charge reads the step
  // rate, which a scheduler with an id publishes to the tree, where a state_observer's
  // on_changed runs), and the process is freed after the unlock (its captured values may hold the
  // last reference to a Python object: an exception's traceback, and the frames and locals in it).
  void reap(int pid) {
    if (test_quiesce_delay_ms > 0) // PR-8: a woken caller reaches its GIL while run() holds it
      std::this_thread::sleep_for(std::chrono::milliseconds(test_quiesce_delay_ms));
    sched.cancel_async_calls_of(pid);
    process_ptr gone; // freed when this returns: the GIL held, the mutex not
    std::lock_guard<std::mutex> lock(control_mutex);
    sched.reap(pid, &gone);
  }

  // Steps (2)-(5) of a priority call: answer `q`, directly or by the active run().
  void priority_call(priority_query &q);

  // The programs' context over `root`, chrooted at `root_path` (none when empty) before the
  // intrinsics are registered into `base`, which becomes `natives`; `h` is the async host.
  void init_context(const std::string &root_path, environment_ptr base,
                    cvc::state_exec::async_host *h) {
    host_proc = make_process();
    host_proc->pid = 0;
    host_proc->status = process_status::ready;
    ictx.sched = &sched;
    ictx.root = root;
    if (!root_path.empty())
      apply_chroot(ictx, *root, root_path);
    ictx.proc = host_proc;
    ictx.pid = 0;
    ictx.uid = "pycvc";
    ictx.cluster_id = "local";
    ictx.node_id = "local";
    natives = std::move(base);
    register_intrinsics(natives, &ictx);
    env = environment::extend(natives);
    // On one scheduler the intrinsics act for the running process, so the Exec's own context
    // serves its children; they keep its owner and extend its natives.
    ictx.spawn_context = [natives = natives](const intrinsics_context &) {
      return spawn_setup{environment::extend(natives), nullptr};
    };
    host = h;
    ictx.host = h; // its group's host (td 4.9, B30); spawned children copy it
  }
};

void Exec::ExecImpl::priority_call(priority_query &q) {
  // (2) Take the control mutex with the GIL held, the order run() uses. Waiting for it so cannot
  // deadlock: no holder of the mutex waits for the GIL. Holding both, a direct answer excludes
  // run() and Python's own calls on the scheduler alike.
  std::unique_lock<std::mutex> lock(control_mutex);
  if (!accepting_queries || std::this_thread::get_id() == run_thread) {
    // (3) No run() is active, or it has quiesced, or this is its thread (a registered function,
    // coroutine or callback): act directly. With no run() active the call is the pump owner
    // (S1-Q4), so it raises while another thread pumps the scheduler through a raw call. A
    // quiesced run() still holds the owner (R1-mid C-m3), and from its quiesce on its thread
    // touches the scheduler only under this mutex (the reap's erase), apart from reap()'s
    // cancel_async_calls_of, which touches only its ended program's calls; raw calls from other
    // threads raise on the owner. So a call during the quiesce acts under the mutex alone.
    std::optional<async_scheduler::pump_owner_scope> owner;
    if (!running)
      owner.emplace(sched);
    answer(sched, q);
    return;
  }
  // (3) A run() pumps on another thread: post the call for it to answer between steps, and wait
  // with the GIL released. Its quiesce answers it too, if the run ends first.
  auto pending = std::make_shared<priority_query>(q);
  queries.push_back(pending);
  control_cmd cmd;
  cmd.what = control_cmd::kind::query;
  cmd.query = [this](scheduler_base &) {
    std::lock_guard<std::mutex> answering(control_mutex);
    answer_queries();
  };
  sched.post_control(q.pid, std::move(cmd));
  // The GIL is released under the mutex (taking it there is what may never happen), and on every
  // path, an exception included, the mutex is unlocked (4) before the GIL is taken back (5).
  struct gil_released_until_unlocked {
    std::unique_lock<std::mutex> &lock;
    PyThreadState *ts = PyEval_SaveThread();
    ~gil_released_until_unlocked() {
      if (lock.owns_lock())
        lock.unlock();
      PyEval_RestoreThread(ts);
    }
  } nogil{lock};
  control_cv.wait(lock, [&] { return pending->done; });
  q = *pending; // (4) the answer, copied out under the mutex
}

Exec::Exec(const std::shared_ptr<cvc::app> &app, PyObject *policy, double idle_timeout) {
  if (!app) // a RuntimeError, as it always was (a bad policy or idle_timeout is a ValueError)
    throw std::runtime_error("pycvc.Exec: null app handle");
  if (!(idle_timeout >= 0.0)) // NaN too
    throw std::invalid_argument("pycvc.Exec: idle_timeout must be a number of seconds, 0 or more");
  cvc::state &root = cvc::state::instance(*app);
  // The policy is fixed for the scheduler's life (docs/STATE_EXEC_LOCKS.md 7.3).
  impl_ = std::make_shared<ExecImpl>(exec_policy(policy, root, *app));
  impl_->app = app; // keep the app (and its compute pool) alive for as long as this Exec exists
  impl_->root = &root;
  impl_->idle_timeout = idle_timeout;
  impl_->test_quiesce_delay_ms = test_quiesce_delay_ms();
  // Warm the compute pool now, on this thread, before any worker touches it. The pool is the app's;
  // only the scheduler is private.
  app->computePool();
  impl_->sched.set_watch_root(impl_->root);
  // The same state_exec defaults as the app's exec scheduler, so a program behaves the same from
  // Python as from Ariadne: scripts are read inside the process (host_parser_defaults) and deep
  // data is handled a slice per step (host_data_defaults), and the app tree's
  // state_exec.defaults.parser.* / data.* keys override them for both.
  impl_->sched.set_parser_defaults(async_scheduler::host_parser_defaults());
  impl_->sched.set_data_defaults(async_scheduler::host_data_defaults());
  // Its locks are the app's (docs/STATE_EXEC_LOCKS.md 8.4, 9.2): one namespace for every Exec and
  // the app's exec scheduler, the home attached now. An Exec may run() on any Python thread, so
  // its home attaches as a threaded host's: cross-thread wherever the build has threads, which a
  // single-mode manager refuses, naming state_exec.locks.threading (8.3). Without threads (the
  // static Emscripten pycvc) auto made the manager single, and it takes that attach (9.5). An app a
  // host made hears of the threaded host here, before its manager is made, if it isn't yet.
  cvc::state_exec::detail::note_threaded_host(*app);
  impl_->sched.set_lock_manager(app->lock_manager(), cvc::state_exec::threaded_host_attach());
  impl_->own_host = std::make_unique<cvc::state_exec::async_host>(impl_->sched, app.get());
  impl_->init_context("", builtins::make_default_environment(), impl_->own_host.get());
}

Exec::Exec(pooled_tag, const std::shared_ptr<cvc::app> &app, const std::string &name,
           double idle_timeout, unsigned spawn_groups) {
  cvc::state &root = cvc::state::instance(*app);
  // The group builds its scheduler as the app's is built (the policy, the watch root, the parser
  // and data defaults, the lock attach in the manager's own mode), with the app pool's pid source
  // and its own registry and random stream (S1.5).
  cvc::state_exec::detail::note_threaded_host(*app); // before the group makes the lock manager
  exec_group::options opts;
  opts.name = name;
  opts.app = app.get();
  // Its programs' owner tag (S2-Q7), which their spawned and forked children keep: one pooled Exec
  // controls none of another's processes (exec_router.h, the owner rule). Its chroot is its group's
  // channel prefix (S2.md section 0, row 23), so its channels are homed here and stay local.
  opts.owner = "pycvc:" + name;
  opts.channel_prefixes = {name};
  impl_ = std::make_shared<ExecImpl>(std::make_unique<exec_group>(std::move(opts)));
  impl_->app = app;
  impl_->root = &root;
  impl_->idle_timeout = idle_timeout;
  app->computePool();
  // Chrooted at its name (td 4.8: an unchrooted Exec locks from the app root), over the frozen
  // builtins rather than a default environment of its own (S1.3).
  impl_->init_context(name, environment::extend(frozen_builtins(*app)), &impl_->group->host());
  if (spawn_groups > 0) {
    // Its spawn set (S3-Q13): `spawn_groups` groups for its owner tag, pumped by run_batch with its
    // group (listed), each child's context made by spawn_child_of over the frozen builtins.
    impl_->child_fns = std::make_shared<child_natives>();
    impl_->child_fns->base = frozen_builtins(*app);
    cvc::spawn_set::options so;
    so.groups = static_cast<int>(spawn_groups);
    so.how = cvc::spawn_set::drive::listed;
    so.context = [from = std::shared_ptr<const child_natives>(impl_->child_fns)](
                     const intrinsics_context &view) { return spawn_child_of(from, view); };
    impl_->spawns =
        std::make_unique<cvc::spawn_set>(*app, impl_->group->opts().owner, std::move(so));
  }
}

exec_group &Exec::group() const { return *impl_->group; }

std::vector<exec_group *> Exec::spawn_groups() const {
  return impl_->spawns ? impl_->spawns->groups() : std::vector<exec_group *>();
}

Exec::~Exec() {
  // No kernel may outlive the private scheduler it posts to: cancel what is in flight and wait for
  // it, with the GIL released (a kernel may be calling into Python). run() already waits on every
  // exit, so this normally has nothing to wait for.
  if (impl_ && impl_->host) {
    Py_BEGIN_ALLOW_THREADS impl_->host->shutdown();
    Py_END_ALLOW_THREADS
  }
  // Its spawn set's groups' kernels likewise (S3-Q13): their teardowns, in the set's, run with the
  // GIL held, and a kernel may be waiting for it.
  if (impl_ && impl_->spawns) {
    const std::vector<exec_group *> groups = impl_->spawns->groups();
    gil_released nogil;
    for (exec_group *g : groups)
      g->host().shutdown();
  }
  // Cancel + drop any un-collected coroutine Tasks and close the asyncio loop (GIL held: ~Exec is
  // called from Python via SWIG).
  if (impl_ && impl_->loop) {
    PyGILState_STATE gil = PyGILState_Ensure();
    for (pending_coro &pc : impl_->pending_coros) {
      if (PyObject *r = PyObject_CallMethod(pc.task, "cancel", nullptr))
        Py_DECREF(r);
      Py_DECREF(pc.task);
    }
    impl_->pending_coros.clear();
    if (PyObject *r = PyObject_CallMethod(impl_->loop, "close", nullptr))
      Py_DECREF(r);
    Py_DECREF(impl_->loop);
    impl_->loop = nullptr;
    PyErr_Clear();
    PyGILState_Release(gil);
  }
}

void Exec::register_fn(const std::string &name, PyObject *callable, bool with_context) {
  check_pump_thread(impl_->sched);
  native_fn fn =
      make_python_native_fn("pycvc.Exec.register_fn", name, callable, with_context, impl_->run_out);
  if (impl_->child_fns) // its spawn set's children bind it too (S3-Q13)
    impl_->child_fns->fns.push_back({name, fn, {}});
  builtins::register_fn(impl_->natives, name, std::move(fn));
}

void Exec::register_async_fn(const std::string &name, PyObject *callable, bool with_call) {
  // An async function on this Exec's host (docs/STATE_EXEC_EXCEPTIONS.md 3): (name args...) parks
  // the program while the callable runs on the app's background task pool, then resumes it with
  // the value or raises the callable's exception at the call (a PythonError). (name-async ...)
  // returns a future.
  check_pump_thread(impl_->sched);
  async_marshal marshal =
      python_async_marshal("pycvc.Exec.register_async_fn", name, callable, with_call);
  if (impl_->child_fns) // its spawn set's children register it again, on their own host (S3-Q13)
    impl_->child_fns->fns.push_back({name, {}, marshal});
  cvc::state_exec::register_async_fn(impl_->natives, *impl_->host, name, std::move(marshal));
}

cvc::state_exec::async_host &Exec::async_host() { return *impl_->host; }

void Exec::register_async_coro(const std::string &name, PyObject *coro_fn) {
  check_pump_thread(impl_->sched);
  if (coro_fn == nullptr || !PyCallable_Check(coro_fn))
    throw std::invalid_argument("pycvc.Exec.register_async_coro: '" + name + "' is not callable");
  // Lazily create the asyncio loop this Exec drives (once, at setup, GIL held by the caller).
  if (impl_->loop == nullptr) {
    PyObject *asyncio = PyImport_ImportModule("asyncio");
    if (asyncio == nullptr)
      throw std::runtime_error("pycvc.Exec.register_async_coro: cannot import asyncio: " +
                               fetch_py_error());
    impl_->loop = PyObject_CallMethod(asyncio, "new_event_loop", nullptr);
    Py_DECREF(asyncio);
    if (impl_->loop == nullptr)
      throw std::runtime_error("pycvc.Exec.register_async_coro: new_event_loop failed: " +
                               fetch_py_error());
  }
  std::shared_ptr<PyObject> holder = own_callable(coro_fn);
  ExecImpl *impl = impl_.get();
  // (name args...) calls coro_fn(*args) -> a coroutine, schedules it as a Task on the loop, and
  // parks the program at the call (an external call of the Exec's host, which no executor runs).
  // run()'s pump steps the loop (drive_coros) and settles the call with the Task's result or its
  // exception, which raises at the call. Its arguments are copied first, as for any async function.
  const auto start = [impl, holder, name](call_args args, bool future) -> value_t {
    value_t result;
    const std::shared_ptr<async_call> call =
        impl->host->begin_external(args.context(), name, future, result);
    const std::string what = "python coro fn '" + name + "'";
    // The verb runs during sync_run (GIL released by the pump) — re-acquire it to touch Python.
    PyGILState_STATE gil = PyGILState_Ensure();
    PyObject *pyargs = values_to_py_tuple(args); // nullptr (error set) on an unconvertible arg
    PyObject *coro = pyargs ? PyObject_CallObject(holder.get(), pyargs) : nullptr;
    Py_XDECREF(pyargs);
    PyObject *task = nullptr;
    if (coro != nullptr) {
      task = PyObject_CallMethod(impl->loop, "create_task", "O", coro);
      Py_DECREF(coro);
    }
    if (task == nullptr) {
      // Nothing to await: the call raises the error once the next drain delivers it.
      std::exception_ptr error = std::make_exception_ptr(take_py_exception(what));
      PyGILState_Release(gil);
      fail_external(*impl->host, call, std::move(error));
    } else {
      impl->pending_coros.push_back({task, call}); // owns the Task ref until collected
      PyGILState_Release(gil);
    }
    return result;
  };
  for (const bool future : {false, true})
    builtins::register_fn(impl_->natives, future ? name + "-async" : name,
                          [start, future](call_args args) -> value_t {
                            value_t argv =
                                make_list(std::vector<value_t>(args.begin(), args.end()));
                            exec_context *const ctx = args.context();
                            auto then = [start, future, ctx](value_t copied) -> value_t {
                              const std::vector<value_t> &items = *std::get<list_ptr>(copied.v);
                              return start(call_args(items, ctx), future);
                            };
                            if (std::none_of(args.begin(), args.end(),
                                             [](const value_t &a) { return is_compound(a); }))
                              return then(std::move(argv));
                            return run_data_job(
                                ctx,
                                make_copy_job(std::move(argv), copy_mode::share, "async arguments"),
                                std::move(then));
                          });
}

std::string Exec::run(const std::string &src, const std::string &dialect, PyObject *in_obj,
                      PyObject *out_obj, PyObject *err_obj) {
  // How src is written (docs/CLEW.md), checked before anything is started.
  parse_options read;
  if (dialect == "clew")
    read.dialect = text_dialect::clew;
  else if (dialect != "sexp")
    throw bad_dialect("Exec.run: unknown dialect \"" + dialect +
                      "\": expected \"sexp\" or \"clew\"");
  // stdin, stdout and stderr (IO-2c), checked too; None is the default.
  const auto given = [](PyObject *o) { return o != nullptr && o != Py_None ? o : nullptr; };
  PyObject *const in_src = given(in_obj);
  PyObject *const out_to = given(out_obj);
  PyObject *const err_to = given(err_obj);
  for (PyObject *o : {out_to, err_to})
    if (o != nullptr && !can_write_to(o))
      throw bad_stdio(std::string("Exec.run: ") + (o == out_to ? "stdout" : "stderr") +
                      " must be a stream (with write) or a callable, not " + Py_TYPE(o)->tp_name);
  if (in_src != nullptr && !PyUnicode_Check(in_src) && !PyBytes_Check(in_src) &&
      !PyByteArray_Check(in_src)) {
    PyObject *it = PyObject_GetIter(in_src);
    if (it == nullptr) {
      PyErr_Clear();
      throw bad_stdio(std::string("Exec.run: stdin must be None, a str, bytes, or an iterable of "
                                  "str or bytes, not ") +
                      Py_TYPE(in_src)->tp_name);
    }
    Py_DECREF(it);
  }
  ExecImpl *const impl = impl_.get();
  // One Exec is driven by ONE thread. A registered fn/coro that calls back into run() (or a second
  // thread, or a kernel while this run() quiesces) would corrupt the shared scheduler + asyncio
  // loop, so reject re-entrancy up front. The test and set are under the control mutex, taken with
  // the GIL held (the one order allowed, docs/STATE_EXEC_LOCKS.md 7.4), and so is what makes this
  // run() the active one before its first step: from here another thread's priority call waits
  // for this run() to answer it between steps. This thread is the scheduler's pump owner from
  // here until run() returns (S1-Q4); while another thread pumps it through a raw call, run()
  // raises.
  {
    std::lock_guard<std::mutex> lock(impl->control_mutex);
    if (impl->running)
      throw std::runtime_error("pycvc.Exec.run: re-entrant call — a registered fn/coro must not "
                               "call run() (use a separate Exec per thread)");
    impl->run_pump_owner.emplace(impl->sched);
    impl->running = true;
    impl->run_thread = std::this_thread::get_id();
    impl->accepting_queries = true;
  }
  const void *const outer_run = running_exec(); // a run() of another Exec this one nests in
  set_running_exec(impl);
  // On EVERY exit: quiesce (if an exit below didn't), cancel+drop any coroutine Tasks still pending
  // for this run (e.g. an orphaned coroutine of a sibling process that never completed) so it can't
  // suppress the NEXT run()'s idle timeout, and clear the running flag, last. PyGILState_Ensure
  // re-acquires the GIL on whatever path we unwind.
  struct RunGuard {
    ExecImpl *impl;
    const void *outer_run;
    ~RunGuard() {
      // A run() that ended before its loop (execute() threw) quiesces here; the others did.
      impl->quiesce();
      if (!impl->pending_coros.empty()) {
        PyGILState_STATE gil = PyGILState_Ensure();
        for (pending_coro &pc : impl->pending_coros) {
          if (PyObject *r = PyObject_CallMethod(pc.task, "cancel", nullptr))
            Py_DECREF(r);
          Py_DECREF(pc.task);
        }
        impl->pending_coros.clear();
        PyErr_Clear();
        PyGILState_Release(gil);
      }
      {
        // The thread's Python state, which needs the GIL (whatever path this unwinds on).
        PyGILState_STATE gil = PyGILState_Ensure();
        set_running_exec(outer_run);
        PyGILState_Release(gil);
      }
      // Last, under the control mutex: until here a second run() raises, and the pump owner is
      // this thread's.
      std::lock_guard<std::mutex> lock(impl->control_mutex);
      impl->run_pump_owner.reset();
      impl->run_thread = std::thread::id();
      impl->running = false;
    }
  } run_guard{impl, outer_run};

  async_scheduler &sched = impl_->sched;
  cvc::state_exec::async_host &host = *impl_->host;
  execute_options opts;
  opts.name = "pycvc";
  opts.env = impl_->env;
  opts.dialect = read.dialect;
  // IO-2c: the run's programs print to out_to (sys.stdout) and read stdin from in_src, through
  // keys of this run's own, released when it returns (after its reap, below).
  const std::string stdio_key = "pycvc.run." + std::to_string(++impl->stdio_runs) + ".";
  run_stdio stdio(sched, {stdio_key + "stdin", stdio_key + "stdout", stdio_key + "stderr"});
  stdio.in = in_src;
  stdio.out = out_to;
  stdio.err = err_to;
  opts.stdio = stdio.pump.binding();
  struct stdio_scope {
    run_output &out; // this Exec's: a second run() of it raises before here
    run_stdio &s;
    ~stdio_scope() {
      out.thread.store(std::thread::id());
      out.now = nullptr;
      s.pump.release();
    }
  } stdio_on{*impl->run_out, stdio};
  impl->run_out->now = &stdio;
  impl->run_out->thread.store(std::this_thread::get_id());
  // A syntax error is read inside the process (parser.step_tokens) and surfaces below as the
  // killed process's exit error; with step_tokens = 0 on the tree, execute() throws it here
  // instead (nothing to clean up yet). Either way run() raises with the parse error's message.
  const int pid = sched.execute(src, opts);
  stdio.pid = pid;

  // Drive the private scheduler to completion. A purely synchronous program finishes in the first
  // slice; a program that parks (await / an async fn) yields, and the pump waits for a kernel to
  // post back, then resumes it. Slices are bounded so a runaway never-parking loop can't wedge the
  // pump. Each drain also charges the async calls still running to their processes (3.8).
  static constexpr uint64_t kSliceSteps = 2000000;
  static constexpr double kSliceSeconds = 0.05;
  static constexpr double kCoroSliceSeconds = 0.005; // asyncio-loop slice per pump iteration
  const double idle_timeout = impl->idle_timeout; // parked with NO pending work this long -> bail
  using clock = std::chrono::steady_clock;
  static constexpr auto kMaxIdleWait = std::chrono::milliseconds(50);
  // Saturating: an infinite idle_timeout never runs out.
  const auto fresh_idle_deadline = [idle_timeout] {
    return cvc::state_exec::detail::time_after(clock::now(), idle_timeout);
  };
  clock::time_point idle_deadline = fresh_idle_deadline();
  std::vector<int> lock_waiters; // the idle rule's lock-waiting pids, reused across passes
  std::optional<value_t> result;
  std::optional<std::string> error; // set -> throw AFTER the pool is quiesced
  bool killed = false;              // the scheduler killed the process (error has its exit error)
  std::exception_ptr failure; // the program failed: its dsl_exception, thrown after the quiesce
  try {
    while (true) {
      sched.drain_ingress(); // deliver kernels' results and posts FIRST, so a parked caller readies
      sched.wake_awaiting(); // re-ready (await …)-parked processes (one frame per drain)
      const bool had_runnable = sched.has_runnable();
      // Release the GIL AROUND the slice: a synchronous Python native_fn stepped here re-acquires
      // it via call_python's PyGILState_Ensure, while an in-flight pool worker running a Python
      // async body is never starved of the GIL by a co-runnable process — the deadlock the review
      // found. A throw out of the slice (a sibling's on_complete) takes the GIL back first.
      {
        gil_released nogil;
        sched.sync_run_steps(kSliceSteps, kSliceSeconds); // reads get_result
      }
      // Coroutine leg: step the asyncio loop a bounded slice and deliver any completed
      // coroutine's result to its parked process (GIL held here). A no-op when no coroutine is
      // pending, so a coro-free Exec is unaffected.
      // IO-2c: stdin fed as the programs read it, and what they printed written out, before the
      // coroutines run, so their prints keep their order too. A stream or stdin that raised ends
      // the run with its exception.
      pump_run_stdio(stdio);
      if (stdio.failure) {
        sched.kill(pid);
        failure = stdio.failure;
        break;
      }
      const bool coros_waited =
          drive_coros(impl_->loop, impl_->pending_coros, host, kCoroSliceSeconds);
      result = sched.get_result(pid);
      if (result)
        break; // the program terminated
      const std::optional<process_info> info = sched.get_process_info(pid);
      if (!info) {
        error = "pycvc.Exec.run: process vanished (pid " + std::to_string(pid) + ")";
        break;
      }
      if (info->status == process_status::failed) {
        // An exception the program didn't catch (docs/STATE_EXEC_EXCEPTIONS.md 2.6): raised as
        // pycvc.dsl_error, or as the Python function's own exception that it was made from.
        try {
          sched.raise_exit_exception(pid);
        } catch (const dsl_exception &) {
          failure = std::current_exception();
        }
        break;
      }
      if (info->status == process_status::killed) {
        // Surface the real failure reason (a thrown Python fn's message, or a resource-limit tag)
        // rather than a generic "killed" — the async scheduler contains a native_fn throw as a
        // kill.
        const std::optional<std::string> ex = sched.get_exit_error(pid);
        error = (ex && !ex->empty())
                    ? *ex
                    : ("pycvc.Exec.run: program killed (pid " + std::to_string(pid) + ")");
        killed = true;
        break;
      }
      // Fast-path only on OUR OWN pid's runnability — has_runnable() scans siblings too, so gating
      // on it would spin (holding the GIL) while our program is actually parked awaiting a worker.
      if (info->status == process_status::ready || info->status == process_status::running) {
        idle_deadline = fresh_idle_deadline();
        continue; // our program has more to run — loop (the next slice releases the GIL again)
      }
      // Our pid is parked (waiting). A pool worker still in flight, or any sibling progress, means
      // a delivery is coming, so keep the idle clock fresh; only a park with NOTHING pending can
      // time out (e.g. a msg-recv on a channel nobody sends to) — safe to abandon then, no worker
      // to outlive us. Work pending here is this home's progress too (docs/STATE_EXEC_LOCKS.md
      // 8.4), which a waiter on another Exec behind one of our processes reads. A lock wait of
      // any of our processes is pending only while another home it waits for makes progress
      // (9.2), as of that progress: the idle window runs from it, so a wait behind a home that
      // stopped is killed about idle_timeout after its last progress. It stores none, so two
      // Execs whose waiters wait on each other's parked holders can't keep each other alive.
      // A post in the lock port (a grant made on another thread after this pass's drain) is work
      // pending too: the next pass applies it. The Exec's lock home is read where it is used, never
      // kept across the loop.
      lock_home &home = *sched.locks();
      if (host.in_flight() > 0 || !impl_->pending_coros.empty() || sched.has_runnable() ||
          had_runnable || home.port_pending()) {
        const clock::time_point now = clock::now();
        idle_deadline = cvc::state_exec::detail::time_after(now, idle_timeout);
        home.store_progress(now);
      } else {
        // The lock rule, only while a process of ours waits for a lock: one search from all of
        // them (lock_waiters, reused across passes).
        lock_waiters.clear();
        if (sched.lock_waiting_count() > 0) {
          sched.lock_waiting_pids(lock_waiters);
          if (const std::optional<clock::time_point> progress =
                  progress_waited_for(home, lock_waiters, idle_timeout, clock::now()))
            idle_deadline = std::max(idle_deadline,
                                     cvc::state_exec::detail::time_after(*progress, idle_timeout));
        }
        if (clock::now() > idle_deadline) {
          const std::optional<std::pair<int, std::string>> named =
              lock_wait_named(sched, *info, lock_waiters);
          sched.kill(pid);
          error = "pycvc.Exec.run: parked with no pending work (pid " + std::to_string(pid);
          if (named) // ", waiting for lock k" for our own wait, else ", pid 2 waiting for lock k"
            *error +=
                (named->first == pid ? std::string(",") : ", pid " + std::to_string(named->first)) +
                " waiting for lock " + lock_home::show(named->second, impl->ictx.root_path);
          *error += ")";
          break;
        }
      }
      // Idle-wait with the GIL released (so a worker can take it and deliver) until there is
      // work: a kernel's post or result, a sleeper's or timed wait's deadline, a call's timeout
      // or charge, or the idle deadline; never longer than kMaxIdleWait, a backstop for work that
      // arrives some other way. Coroutines on the asyncio loop are this loop's to drive: while one
      // is pending, a slice that waited (coros_waited) was this iteration's wait, and the loop
      // goes on at once (another wait here would hold asyncio off for as long). A slice that
      // returned at once gets a 5 ms beat instead, so the loop doesn't spin: the old 1 ms sleep
      // lasted a ~15.6 ms timer tick there. Processes parked until the next pump (await) make it
      // a 1 ms beat, as it was. These beats burn no CPU (wakeup).
      if (!impl_->pending_coros.empty() && coros_waited)
        continue;
      clock::time_point until =
          std::min(idle_deadline, clock::time_point(clock::now() + kMaxIdleWait));
      if (!impl_->pending_coros.empty())
        until = std::min(until, clock::now() + std::chrono::milliseconds(5));
      if (sched.awaiting_frame_count() > 0)
        until = std::min(until, clock::now() + std::chrono::milliseconds(1));
      gil_released nogil;
      sched.wait_for_work(until);
    }
  } catch (...) {
    sched.kill(pid); // cancels its calls in flight
    impl->quiesce(); // after the last step and the kill: no priority call is left waiting
    wait_idle(host); // never leave a kernel touching our (about-to-unwind) scheduler
    impl->reap(pid); // under the control mutex
    throw;
  }
  // The last step is done (and any kill): answer the priority calls still waiting, and let later
  // ones act directly, under the control mutex.
  impl->quiesce();
  // No kernel of this run may outlive it: wait (GIL released) BEFORE we reap the process or return
  // to Python, so a kernel can never post to / be destroyed against a torn-down scheduler.
  wait_idle(host);
  impl->reap(pid); // drop the finished/killed process from the private scheduler (no leak)
  if (killed) {
    // A script read inside its process (parser.step_tokens) reports a syntax error only as the
    // exit error's text. Re-parse it, so a syntax error raises pycvc.parse_error with its position
    // either way, as it does when the script is parsed at submit.
    parse_options again = parse_options_from_state(*impl_->root, {}, sched.parser_defaults());
    again.dialect = read.dialect;
    (void)parse_all(src, again);
  }
  if (failure)
    std::rethrow_exception(failure);
  if (error)
    throw std::runtime_error(*error);
  if (!result.has_value())
    throw std::runtime_error("pycvc.Exec.run: program produced no result (pid " +
                             std::to_string(pid) + ")");
  return render_result(*result);
}

bool Exec::set_priority(int pid, int priority) {
  check_not_in_other_run(impl_.get()); // (1)
  priority_query q;
  q.pid = pid;
  q.set_to = priority;
  impl_->priority_call(q); // (2)-(5)
  if (!q.error.empty())
    throw std::runtime_error(q.error);
  return q.applied;
}

PyObject *Exec::get_priority(int pid) {
  check_not_in_other_run(impl_.get()); // (1)
  priority_query q;
  q.pid = pid;
  impl_->priority_call(q); // (2)-(5): the GIL is held again, the control mutex isn't
  if (!q.error.empty())
    throw std::runtime_error(q.error);
  if (!q.info)
    Py_RETURN_NONE;
  return priority_info_to_py(*q.info);
}

PyObject *Exec::lock_query(const std::string &prefix) {
  // (lock-query prefix)'s reading of the prefix: "" (or blanks) is every key under the Exec's
  // root, anything else a key as a program writes it (app-global with a leading '/').
  ExecImpl *const impl = impl_.get();
  const intrinsics_context &ctx = impl->ictx;
  std::string abs = ctx.root_path;
  if (prefix.find_first_not_of(" \t\r\n\f\v") != std::string::npos)
    abs = cvc::state_exec::detail::resolve_lock_key(ctx, prefix, "Exec.lock_query");
  // Straight to the manager, from any thread (docs/STATE_EXEC_LOCKS.md 7.4): it never waits for
  // run() or the control mutex, only for the manager's mutex, which nothing holds while it waits
  // for the GIL. The home is the viewer, with the owner its programs run as (a pooled Exec's tag,
  // S2-Q7; a plain Exec's ""), so only this Exec's pids show: its manager and id are copied while
  // the GIL is held, and the home itself is never touched without it. The GIL is released for the
  // query and taken back once it has returned, and only then are Python objects made.
  const lock_home &home = *impl->sched.locks();
  const std::shared_ptr<lock_manager> manager = home.manager_ptr();
  const cvc::state_exec::detail::home_id viewer = home.id();
  const std::string owner = impl->group ? impl->group->opts().owner : std::string();
  lock_query_result r;
  {
    gil_released nogil;
    r = manager->table().query(abs, viewer, owner);
  }
  return value_to_py(lock_query_value(r, ctx.root_path));
}

cvc::state_exec::parse_options Exec::parser_defaults() const {
  return impl_->sched.parser_defaults();
}

void Exec::set_parser_defaults(const cvc::state_exec::parse_options &defaults) {
  check_pump_thread(impl_->sched);
  impl_->sched.set_parser_defaults(defaults);
}

cvc::state_exec::data_options Exec::data_defaults() const { return impl_->sched.data_defaults(); }

void Exec::set_data_defaults(const cvc::state_exec::data_options &defaults) {
  check_pump_thread(impl_->sched);
  impl_->sched.set_data_defaults(defaults);
}

cvc::state_exec::async_scheduler &Exec::scheduler() { return impl_->sched; }

// The Exec's own registry (S1.12), whichever thread ran its programs. Its steps change it, so this
// is the pump thread's too.
std::size_t Exec::tracked_objects() const {
  check_pump_thread(impl_->sched);
  return cvc::state_exec::tracked_objects(impl_->group ? *impl_->group->registry()
                                                       : *impl_->registry);
}

cvc::state_exec::cycle_stats Exec::collect_cycles() {
  // As the pump owner (S1-Q4) for the whole collection: it raises while another thread pumps,
  // and no run() starts meanwhile, with the GIL released while it walks.
  async_scheduler::pump_owner_scope owner(impl_->sched);
  cycle_registry &r = impl_->group ? *impl_->group->registry() : *impl_->registry;
  gil_released nogil;
  return cvc::state_exec::collect_cycles(r);
}

namespace {

// run_all's notifier (S2-Q6), on each pooled group's scheduler for the batch: a post to any of
// them sets the batch flag, then notifies the batch's wakeup. It runs on the posting thread under
// the group's notifier lock (detail::wake_notifier's rules): a store and a signal.
void batch_notify(void *ctx) noexcept {
  batch_control &c = *static_cast<batch_control *>(ctx);
  c.posted.store(true, std::memory_order_release);
  c.wake.notify();
}

std::string pid_text(int pid) { return " (pid " + std::to_string(pid) + ")"; }

} // namespace

bool Exec::take_outcome(ExecImpl &impl, int pid, const std::string &source, batch_outcome &o,
                        std::optional<process_info> &info) {
  async_scheduler &sched = impl.sched;
  const auto fail = [&o](const std::string &what) {
    o.error = std::make_exception_ptr(std::runtime_error(what));
  };
  // The program ended: its calls cancelled, its process reaped and freed here, the GIL released
  // (what it holds of Python is freed under the GIL its owner takes).
  const auto reap = [&sched, pid] {
    sched.cancel_async_calls_of(pid);
    process_ptr gone;
    sched.reap(pid, &gone);
  };
  if (std::optional<value_t> result = sched.get_result(pid)) {
    o.result = render_result(*result);
    reap();
    return true;
  }
  info = sched.get_process_info(pid);
  if (!info) {
    fail("pycvc.ExecPool.run_all: process vanished" + pid_text(pid));
    return true;
  }
  if (info->status == process_status::failed) {
    // Its uncaught exception, as run() raises it.
    try {
      sched.raise_exit_exception(pid);
      fail("pycvc.ExecPool.run_all: program produced no result" + pid_text(pid));
    } catch (const dsl_exception &) {
      o.error = std::current_exception();
    }
    reap();
    return true;
  }
  if (info->status == process_status::killed) {
    const std::optional<std::string> ex = sched.get_exit_error(pid);
    const std::string error =
        ex && !ex->empty() ? *ex : "pycvc.ExecPool.run_all: program killed" + pid_text(pid);
    reap();
    // A syntax error read inside the process is only its exit error's text: re-parsed, it
    // raises pycvc.parse_error with its position, as run() does.
    try {
      (void)parse_all(source, parse_options_from_state(*impl.root, {}, sched.parser_defaults()));
      fail(error);
    } catch (...) {
      o.error = std::current_exception();
    }
    return true;
  }
  return false;
}

std::vector<Exec::batch_outcome> Exec::run_batch(cvc::exec_pool &pool, std::span<Exec *const> execs,
                                                 std::span<const std::string> programs,
                                                 bool fresh_env, batch_control &control,
                                                 cvc::app &app) {
  using clock = std::chrono::steady_clock;
  // A group's slice per round, as run()'s.
  static constexpr uint64_t kSliceSteps = 2000000;
  static constexpr double kSliceSeconds = 0.05;
  // The batch wait's longest, a backstop for work that arrives some other way, as run()'s
  // kMaxIdleWait.
  static constexpr auto kMaxBatchWait = std::chrono::milliseconds(50);
  const std::atomic<bool> &closing = control.closing;
  std::vector<batch_outcome> out(programs.size());
  struct slot {
    ExecImpl *impl;
    std::deque<std::size_t> queue; // its programs not started yet, in order
    std::size_t prog = 0;          // the program running
    int pid = -1;                  // its process; -1 while none runs
    bool had_runnable = false;     // something was runnable after the round's drain and wake
    clock::time_point idle_deadline{};
    // Its pooled Exec's spawn set's groups (S3-Q13), pumped with its group while a program runs;
    // and whether a child in them was runnable after the round's drain and wake.
    std::vector<exec_group *> spawn_groups;
    bool spawns_had_runnable = false;
  };
  std::vector<slot> slots;
  for (Exec *e : execs) {
    slots.push_back({e->impl_.get(), {}});
    slots.back().spawn_groups = e->spawn_groups();
  }
  if (slots.empty())
    return out;
  for (std::size_t i = 0; i < programs.size(); ++i)
    slots[i % slots.size()].queue.push_back(i);
  const auto fail = [&](std::size_t prog, const std::string &what) {
    out[prog].error = std::make_exception_ptr(std::runtime_error(what));
  };
  static constexpr const char *kClosed = "pycvc.ExecPool.run_all: the pool was closed";
  // The program ended: its calls cancelled, its process reaped and freed here, the GIL released
  // (what it holds of Python is freed under the GIL its owner takes).
  const auto reap = [](slot &s) {
    s.impl->sched.cancel_async_calls_of(s.pid);
    process_ptr gone;
    s.impl->sched.reap(s.pid, &gone);
    s.pid = -1;
  };
  std::vector<exec_group *> groups;
  std::vector<int> lock_waiters;
  // Whether slot `s`'s spawn set has a busy child (S3-Q13): one runnable after the round's drain
  // and wake or now, a post its group has not applied (a spawn entry, a message, a result) or a
  // kernel in flight on its group's host. That is work pending for the program's idle rule, as its
  // own group's is: a parent waiting on busy children is not idle. A child parked with none of
  // these (a msg-recv nobody answers) keeps no parent alive.
  const auto spawns_busy = [](const slot &s) {
    if (s.spawns_had_runnable)
      return true;
    for (exec_group *g : s.spawn_groups)
      if (g->sched().has_runnable() || g->sched().has_pending_ingress() ||
          g->host().in_flight() > 0)
        return true;
    return false;
  };
  // The spawn sets' ended children (R3a F4), reaped here between rounds, where this thread is
  // their groups' only driver, and once more as the batch ends: a long-lived pool keeps none, each
  // with its env, context, directory entry and published row (ExecPool.info has nothing for it
  // then; inspect reads its status from the set's ring). Between rounds a group is listed only
  // when its table holds more processes than it has live ones, so a round with nothing ended
  // costs two counts; a spawn entry still queued counts as live there and only puts a reap off to
  // the next round. The last pass (`every`) lists each group, since nothing drains a queued entry
  // after the last round (the R3 skeptic's Y-1).
  const auto reap_spawns = [&slots](bool every) {
    for (const slot &s : slots)
      for (exec_group *g : s.spawn_groups) {
        async_scheduler &sched = g->sched();
        if (!every && static_cast<std::size_t>(sched.process_count()) <= sched.live_processes())
          continue;
        for (const process_info &info : sched.list_processes())
          if (is_finished(info.status))
            sched.reap(info.pid); // freed here, the GIL taken for what it holds of Python
      }
  };
  // After a round, run()'s tests on slot `s`'s program: ended (its outcome set, its process
  // reaped), runnable (true), or parked, killed past its idle limit.
  const auto settle = [&](slot &s) -> bool {
    async_scheduler &sched = s.impl->sched;
    const int pid = s.pid;
    std::optional<process_info> info;
    if (take_outcome(*s.impl, pid, programs[s.prog], out[s.prog], info)) {
      s.pid = -1;
      return false;
    }
    if (closing.load(std::memory_order_acquire)) {
      // ExecPool.close() from another thread: what still runs is killed.
      sched.kill(pid);
      fail(s.prog, kClosed);
      reap(s);
      return false;
    }
    if (info->status == process_status::ready || info->status == process_status::running) {
      s.idle_deadline = cvc::state_exec::detail::time_after(clock::now(), s.impl->idle_timeout);
      return true;
    }
    // Parked: run()'s idle rule (docs/STATE_EXEC_LOCKS.md 8.4, 9.2).
    lock_home &home = *sched.locks();
    const double idle_timeout = s.impl->idle_timeout;
    if (s.impl->host->in_flight() > 0 || sched.has_runnable() || s.had_runnable ||
        home.port_pending() || spawns_busy(s)) {
      const clock::time_point now = clock::now();
      s.idle_deadline = cvc::state_exec::detail::time_after(now, idle_timeout);
      home.store_progress(now);
      return false;
    }
    lock_waiters.clear();
    if (sched.lock_waiting_count() > 0) {
      sched.lock_waiting_pids(lock_waiters);
      if (const std::optional<clock::time_point> progress =
              progress_waited_for(home, lock_waiters, idle_timeout, clock::now()))
        s.idle_deadline =
            std::max(s.idle_deadline, cvc::state_exec::detail::time_after(*progress, idle_timeout));
    }
    if (clock::now() > s.idle_deadline) {
      const std::optional<std::pair<int, std::string>> named =
          lock_wait_named(sched, *info, lock_waiters);
      sched.kill(pid);
      std::string error =
          "pycvc.ExecPool.run_all: parked with no pending work (pid " + std::to_string(pid);
      if (named)
        error +=
            (named->first == pid ? std::string(",") : ", pid " + std::to_string(named->first)) +
            " waiting for lock " + lock_home::show(named->second, s.impl->ictx.root_path);
      fail(s.prog, error + ")");
      reap(s);
    }
    return false;
  };
  // Group 0, the home of the pooled programs' keys outside every chroot (exec_router.h's homes),
  // which no pooled pump drains. Once it exists (app::exec_scheduler_probe, which never builds it),
  // this thread drains it before each round while it has posts, so what the batch posted there (a
  // send, a subscribe) is applied and its deliveries reach the pooled groups. Its own processes are
  // not stepped. Its pump owner is taken, not checked first: held by another thread (an Ariadne
  // frame, kill_owner, another pool's batch), the take throws kPumpedElsewhereError and this round
  // skips the drain, which that thread's pump does. Never from inside one of its own steps (run_all
  // called by a host function of it), where a drain would apply posts under the step: the batch
  // leaves it then.
  async_scheduler *group0 = nullptr;
  bool leave_group0 = false;
  const auto group0_now = [&]() -> async_scheduler * {
    if (group0 == nullptr)
      group0 = app.exec_scheduler_probe(); // once built, it lives as long as the app
    return leave_group0 ? nullptr : group0;
  };
  // Posts there this thread could drain now (not another thread's to drain): a reason to round.
  const auto group0_posted = [&] {
    async_scheduler *const g = group0_now();
    return g != nullptr && g->has_pending_ingress() && !g->pumped_elsewhere();
  };
  const auto drain_group0 = [&] {
    async_scheduler *const g = group0_now();
    if (g == nullptr || !g->has_pending_ingress())
      return;
    std::optional<async_scheduler::pump_owner_scope> owner;
    try {
      owner.emplace(*g);
    } catch (const std::runtime_error &e) {
      if (std::string_view(e.what()) != kPumpedElsewhereError)
        throw;
      return;
    }
    if (g->current_pid() >= 0)
      leave_group0 = true;
    else
      g->drain_ingress();
  };
  // The batch wait (S2-Q6): for the batch, a post to any pooled group calls batch_notify. Every
  // notifier is cleared on each way out, after the last kernel has ended, before the batch returns.
  // Their spawn sets' groups carry it too (S3-Q13): a child's post (a message to its parent, a
  // kernel's result, a spawn entry) ends the batch wait.
  control.posted.store(false, std::memory_order_relaxed);
  struct notifier_scope {
    std::vector<async_scheduler *> scheds;
    ~notifier_scope() {
      for (async_scheduler *s : scheds)
        s->set_wake_notifier(nullptr, nullptr);
    }
  } notifiers;
  for (Exec *e : execs)
    notifiers.scheds.push_back(&e->impl_->sched);
  for (const slot &s : slots)
    for (exec_group *g : s.spawn_groups)
      notifiers.scheds.push_back(&g->sched());
  for (async_scheduler *s : notifiers.scheds)
    s->set_wake_notifier(&batch_notify, &control);
  const auto wait_spawns_idle = [&slots] {
    for (const slot &s : slots)
      for (exec_group *g : s.spawn_groups)
        g->host().wait_idle();
  };
  try {
    for (;;) {
      // Each pooled Exec with no program running starts its next one. One that cannot start (a
      // syntax error, with parser.step_tokens 0 on the tree) has its error at once.
      for (slot &s : slots) {
        while (s.pid < 0 && !s.queue.empty()) {
          s.prog = s.queue.front();
          s.queue.pop_front();
          if (closing.load(std::memory_order_acquire)) {
            fail(s.prog, kClosed);
            continue;
          }
          try {
            execute_options opts;
            opts.name = "pycvc";
            opts.owner = s.impl->group->opts().owner; // its pooled Exec's tag (S2-Q7)
            opts.env = fresh_env ? environment::extend(s.impl->natives) : s.impl->env;
            s.pid = s.impl->group->execute(programs[s.prog], opts);
            s.idle_deadline =
                cvc::state_exec::detail::time_after(clock::now(), s.impl->idle_timeout);
          } catch (...) {
            out[s.prog].error = std::current_exception();
          }
        }
      }
      drain_group0();
      reap_spawns(false);
      groups.clear();
      for (slot &s : slots)
        if (s.pid >= 0) {
          // The round's drain and wake first, here between pumps, then the runnable test, as
          // run() orders them: a process they ready (a frame-yield's await, a kernel's result) is
          // pending work for the idle rule (R1-mid S-M2). The pump's own drain and wake then find
          // only what arrives meanwhile.
          async_scheduler &sched = s.impl->sched;
          sched.drain_ingress();
          sched.wake_awaiting();
          s.had_runnable = sched.has_runnable();
          groups.push_back(s.impl->group.get());
          // Its spawn set's groups in the same round, drained and woken here as its group is
          // (S3-Q13), so a child they ready (a spawn entry, a delivery) is pending work.
          s.spawns_had_runnable = false;
          for (exec_group *g : s.spawn_groups) {
            g->sched().drain_ingress();
            g->sched().wake_awaiting();
            s.spawns_had_runnable = s.spawns_had_runnable || g->sched().has_runnable();
            groups.push_back(g);
          }
        }
      if (groups.empty())
        break;
      // The batch flag is cleared before the round, so a post from here on sets it. The exchange
      // reads the last post's store, so what that post queued is the pumps' drains' to find.
      (void)control.posted.exchange(false, std::memory_order_acq_rel);
      // One fork-join round: each group pumped once, on the pool's workers and this thread.
      pool.pump_all(groups, pump_budget{kSliceSteps, kSliceSeconds}, clock::time_point::max());
      bool runnable = false;
      for (slot &s : slots)
        if (s.pid >= 0)
          runnable = settle(s) || runnable;
      if (runnable)
        continue;
      // Pump again at once only for what a pump would do now: a runnable process, a program to
      // start, a post since the round began (the batch flag: a message, a kernel's result, a
      // control or a lock post, to any group; or a post to group 0 this thread drains), or a
      // deadline of a group's run report already passed. Otherwise the batch waits once for all
      // its groups (S2-Q6), until the earliest of their reports' deadlines (a timer, a call's
      // timeout or charge, the 1 ms beat of a process waiting for the next frame, as run() beats
      // it, a collection falling due) and their idle limits, at most kMaxBatchWait. The reports are
      // read here, after the join, as the round's other state is; no group's wait_for_work blocks
      // while the batch's notifier is installed. (Group 0 gets no notifier: a post to it from
      // outside the batch is found at the wait's end.)
      bool work = group0_posted();
      std::size_t parked = 0;
      clock::time_point until = clock::now() + kMaxBatchWait;
      bool precise = false; // `until` is a sleeper's or a timed wait's (wakeup::wait_until)
      const auto earliest = [&until, &precise](clock::time_point t, bool p) {
        if (t < until) {
          until = t;
          precise = p;
        } else if (t == until) {
          precise = precise || p;
        }
      };
      for (slot &s : slots) {
        if (s.pid < 0) {
          work = work || !s.queue.empty();
          continue;
        }
        async_scheduler &sched = s.impl->sched;
        const async_scheduler::run_report &left = sched.last_run_report();
        work = work || sched.has_runnable();
        earliest(left.next_deadline, left.precise);
        earliest(s.idle_deadline, false);
        for (exec_group *g : s.spawn_groups) { // and its spawn set's children's (S3-Q13)
          const async_scheduler::run_report &theirs = g->sched().last_run_report();
          work = work || g->sched().has_runnable();
          earliest(theirs.next_deadline, theirs.precise);
        }
        ++parked;
      }
      if (work || parked == 0 || control.posted.load(std::memory_order_acquire) ||
          closing.load(std::memory_order_acquire) || until <= clock::now())
        continue;
      // The batch wait, the GIL released (run_all's): a post to any group ends it (a wake with no
      // post since the round began is a stale one, of a post the round found), as does close().
      control.waits.fetch_add(1, std::memory_order_relaxed);
      bool timed_out = false;
      while (!control.posted.load(std::memory_order_acquire) &&
             !closing.load(std::memory_order_acquire))
        if (!control.wake.wait_until(until, precise)) {
          timed_out = true;
          break;
        }
      if (timed_out) {
        // Counted when work was posted meanwhile and its wake never came (ExecPool.stats()): the
        // flag, or a probe (its deadline passed: it never blocks) finding work at a group whose
        // own deadline is more than kGrace off, which only a post makes. A wake in flight at the
        // deadline gets kGrace more.
        constexpr auto kGrace = std::chrono::milliseconds(1);
        const clock::time_point off = clock::now() + kGrace;
        bool pending = control.posted.load(std::memory_order_acquire);
        const auto probe = [&pending, off](async_scheduler &sched) {
          if (!pending && sched.last_run_report().next_deadline > off)
            pending = sched.wait_for_work(clock::time_point::min());
        };
        for (slot &s : slots)
          if (s.pid >= 0) {
            probe(s.impl->sched);
            for (exec_group *g : s.spawn_groups)
              probe(g->sched());
          }
        if (pending && !control.wake.wait_until(clock::now() + kGrace))
          control.wait_timeouts.fetch_add(1, std::memory_order_relaxed);
      }
    }
  } catch (...) {
    // As run()'s catch: what runs is killed, no kernel outlives the batch, and the processes are
    // reaped.
    for (slot &s : slots)
      if (s.pid >= 0)
        try {
          s.impl->sched.kill(s.pid);
        } catch (...) {
        }
    for (Exec *e : execs)
      e->impl_->host->wait_idle();
    wait_spawns_idle();
    for (slot &s : slots)
      if (s.pid >= 0)
        try {
          reap(s);
        } catch (...) {
        }
    throw;
  }
  // No kernel of the batch outlives it, its spawn sets' children's included. Then every ended
  // child goes too. The programs' outcomes are in already: a throw there (a tree slot the reaps'
  // cancels run) is logged and leaves what it did not reap to the next batch, never the outcomes.
  for (Exec *e : execs)
    e->impl_->host->wait_idle();
  wait_spawns_idle();
  try {
    reap_spawns(true);
  } catch (...) {
    std::string what = "an unknown error";
    try {
      throw;
    } catch (const std::exception &e) {
      what = e.what();
    } catch (...) {
    }
    try {
      app.log(1, "pycvc.ExecPool: reaping its spawn groups' ended children: " + what);
    } catch (...) {
    }
  }
  return out;
}

std::vector<Exec::batch_outcome> Exec::run_batch_continuous(cvc::exec_pool &pool,
                                                            std::span<Exec *const> execs,
                                                            std::span<const std::string> programs,
                                                            bool fresh_env, batch_control &control,
                                                            cvc::app &app) {
  using clock = std::chrono::steady_clock;
  using cvc::state_exec::detail::time_after;
  // pump_host's time a turn: where this thread pumps the groups (no workers, deterministic mode),
  // an ended program is settled and the next one started between pumps, as the bench's host does.
  static constexpr double kHostSlice = 1e-3;
  static constexpr const char *kClosed = "pycvc.ExecPool.run_all: the pool was closed";
  const std::atomic<bool> &closing = control.closing;
  std::vector<batch_outcome> out(programs.size());
  if (execs.empty())
    return out;
  // Per slot, whether its program ended: set by the host entry its on_end queues for this thread
  // (a worker's pump), or by the on_end itself where it runs inline (this thread's pump or kill).
  // Shared with the on_ends, which their processes keep until they are reaped.
  struct ends_state {
    explicit ends_state(std::size_t n) : ended(n) {}
    std::vector<std::atomic<bool>> ended;
  };
  const auto ends = std::make_shared<ends_state>(execs.size());
  const std::shared_ptr<std::atomic<bool>> attached = control.attached;
  struct slot {
    ExecImpl *impl;
    exec_group *group;
    std::vector<exec_group *> spawn_groups; // its pooled Exec's spawn set's (S3-Q13)
    std::deque<std::size_t> queue;          // its programs not started yet, in order
    std::size_t prog = 0;                   // the program running
    int pid = -1;                           // its process; -1 while none runs
    bool failed = false; // its group failed (take_failed): its programs not started fail
    clock::time_point idle_deadline{};
    clock::time_point next_look{};
    std::uint64_t steps_seen = 0; // its groups' total steps at its last look
  };
  std::vector<slot> slots;
  slots.reserve(execs.size());
  for (Exec *e : execs)
    slots.push_back({e->impl_.get(), e->impl_->group.get(), e->spawn_groups(), {}});
  for (std::size_t i = 0; i < programs.size(); ++i)
    slots[i % slots.size()].queue.push_back(i);
  const auto fail = [&](std::size_t prog, const std::string &what) {
    out[prog].error = std::make_exception_ptr(std::runtime_error(what));
  };
  // The longest gap between two looks at a slot's running program: a quarter of its idle limit,
  // at least 1 ms, at most control.look_cap. A parked program is killed at most that long after
  // its limit.
  const auto look_every = [&control](const slot &s) {
    return std::clamp(s.impl->idle_timeout / 4, 1e-3, control.look_cap);
  };
  // The program ended: its calls cancelled, its process reaped and freed here, the GIL released.
  const auto reap = [](slot &s) {
    s.impl->sched.cancel_async_calls_of(s.pid);
    process_ptr gone;
    s.impl->sched.reap(s.pid, &gone);
    s.pid = -1;
  };

  // Every group attached for the batch, this thread their attaching thread, and detached on each
  // way out. `attached` is cleared first: an on_end or close()'s query that runs from then on
  // queues no host entry.
  struct attach_scope {
    cvc::exec_pool &pool;
    std::atomic<bool> &attached;
    std::vector<exec_group *> groups;
    void detach_all() noexcept {
      attached.store(false, std::memory_order_release);
      for (exec_group *g : groups)
        try {
          if (pool.attached(*g))
            pool.detach(*g);
        } catch (...) {
        }
      groups.clear();
    }
    ~attach_scope() { detach_all(); }
  } att{pool, *attached, {}};
  for (const slot &s : slots) {
    pool.attach(*s.group);
    att.groups.push_back(s.group);
    for (exec_group *g : s.spawn_groups) {
      pool.attach(*g);
      att.groups.push_back(g);
    }
  }
  attached->store(true, std::memory_order_release);

  // Slot k's next programs, under its group's token, as run_batch starts them; its program's
  // on_end marks the slot ended, through a host entry when a worker pumps its group.
  const auto start = [&](std::size_t k) {
    slot &s = slots[k];
    const auto refuse = [&](const std::string &why) {
      for (std::size_t prog : s.queue)
        fail(prog, why);
      s.queue.clear();
    };
    if (closing.load(std::memory_order_acquire))
      return refuse(kClosed);
    if (s.failed)
      return refuse("pycvc.ExecPool.run_all: pooled group '" + s.group->opts().name +
                    "' failed (a C++ exception escaped its pump)");
    pool.with_group(*s.group, [&] {
      while (s.pid < 0 && !s.queue.empty()) {
        s.prog = s.queue.front();
        s.queue.pop_front();
        ends->ended[k].store(false, std::memory_order_relaxed);
        try {
          execute_options opts;
          opts.name = "pycvc";
          opts.owner = s.group->opts().owner; // its pooled Exec's tag (S2-Q7)
          opts.env = fresh_env ? environment::extend(s.impl->natives) : s.impl->env;
          opts.on_end = [ends, k, pool = &pool, group = s.group, attached](const process &) {
            const auto mark = [ends, k] { ends->ended[k].store(true, std::memory_order_release); };
            if (!attached->load(std::memory_order_acquire))
              return mark();
            try {
              pool->run_on_host(*group, mark); // inline unless a worker pumps the group
            } catch (...) {
              mark(); // found at its next look
            }
          };
          s.pid = s.group->execute(programs[s.prog], opts);
          const clock::time_point now = clock::now();
          s.idle_deadline = time_after(now, s.impl->idle_timeout);
          s.next_look = time_after(now, look_every(s));
          s.steps_seen = s.impl->sched.get_stats().total_steps;
        } catch (...) {
          out[s.prog].error = std::current_exception();
        }
      }
    });
  };

  // Slot s's spawn set's groups, each under its token: their total steps and whether a child is
  // busy (runnable, a post its group has not applied, waiting for the next frame, a kernel in
  // flight) are added to `steps` and `busy`, for its program's idle rule (S3-Q13: busy children
  // keep their parent alive, merely live ones do not); and their ended children are reaped
  // (R3a F4), from a group whose table holds more processes than live ones.
  const auto visit_spawns = [&pool](const slot &s, std::uint64_t &steps, bool &busy) {
    for (exec_group *g : s.spawn_groups)
      pool.with_group(*g, [&] {
        async_scheduler &sched = g->sched();
        steps += sched.get_stats().total_steps;
        busy = busy || sched.has_runnable() || sched.has_pending_ingress() ||
               sched.awaiting_frame_count() > 0 || g->host().in_flight() > 0;
        if (static_cast<std::size_t>(sched.process_count()) <= sched.live_processes())
          return;
        for (const process_info &info : sched.list_processes())
          if (is_finished(info.status))
            sched.reap(info.pid); // freed here, the GIL taken for what it holds of Python
      });
  };
  // A look at slot s's program, under its group's token: ended (its outcome taken: true); else
  // run()'s idle rule (docs/STATE_EXEC_LOCKS.md 8.4, 9.2), read under the tokens where fork-join
  // reads it between rounds. Running, with work pending (a kernel in flight, a runnable process, a
  // frame waiter, a post or a lock post not applied, a busy child), or its groups stepped since
  // its last look: its deadline moves on. Else it is parked with nothing pending, and killed once
  // past its idle limit (true). A process that steps between two looks moves its group's steps,
  // so a program is killed only after its limit, and at most a look's gap after it.
  const auto look = [&](slot &s) -> bool {
    std::uint64_t steps = 0;
    bool busy = false;
    visit_spawns(s, steps, busy);
    bool ended = false;
    pool.with_group(*s.group, [&] {
      std::optional<process_info> info;
      if (take_outcome(*s.impl, s.pid, programs[s.prog], out[s.prog], info)) {
        s.pid = -1;
        ended = true;
        return;
      }
      async_scheduler &sched = s.impl->sched;
      lock_home &home = *sched.locks();
      const double idle_timeout = s.impl->idle_timeout;
      steps += sched.get_stats().total_steps;
      const bool stepped = steps != s.steps_seen;
      s.steps_seen = steps;
      const clock::time_point now = clock::now();
      if (stepped || busy || info->status == process_status::ready ||
          info->status == process_status::running || s.impl->host->in_flight() > 0 ||
          sched.has_runnable() || sched.awaiting_frame_count() > 0 || sched.has_pending_ingress() ||
          home.port_pending()) {
        s.idle_deadline = time_after(now, idle_timeout);
        home.store_progress(now);
        return;
      }
      std::vector<int> lock_waiters;
      if (sched.lock_waiting_count() > 0) {
        sched.lock_waiting_pids(lock_waiters);
        if (const std::optional<clock::time_point> progress =
                progress_waited_for(home, lock_waiters, idle_timeout, now))
          s.idle_deadline = std::max(s.idle_deadline, time_after(*progress, idle_timeout));
      }
      if (clock::now() <= s.idle_deadline)
        return;
      const std::optional<std::pair<int, std::string>> named =
          lock_wait_named(sched, *info, lock_waiters);
      sched.kill(s.pid);
      std::string error =
          "pycvc.ExecPool.run_all: parked with no pending work (pid " + std::to_string(s.pid);
      if (named)
        error +=
            (named->first == s.pid ? std::string(",") : ", pid " + std::to_string(named->first)) +
            " waiting for lock " + lock_home::show(named->second, s.impl->ictx.root_path);
      fail(s.prog, error + ")");
      reap(s);
      ended = true;
    });
    s.next_look = time_after(clock::now(), look_every(s));
    return ended;
  };
  // ExecPool.close() from another thread: slot s's program, unless it ended already, is killed.
  const auto close_slot = [&](slot &s) {
    pool.with_group(*s.group, [&] {
      std::optional<process_info> info;
      if (take_outcome(*s.impl, s.pid, programs[s.prog], out[s.prog], info)) {
        s.pid = -1;
        return;
      }
      s.impl->sched.kill(s.pid);
      fail(s.prog, kClosed);
      reap(s);
    });
  };

  // Group 0, the home of the programs' keys outside every chroot, drained by this thread each turn
  // while it has posts, as run_batch drains it before each round (the same rules: its pump owner
  // taken in a try, never from inside one of its own steps, its processes not stepped). No wake
  // reaches this thread for a post there, so while group 0 exists the batch waits at most
  // `group0_wait`: 1 ms after a turn whose drain applied posts, doubling each turn without one, up
  // to control.beat.
  async_scheduler *group0 = nullptr;
  bool leave_group0 = false;
  const auto group0_now = [&]() -> async_scheduler * {
    if (group0 == nullptr)
      group0 = app.exec_scheduler_probe(); // once built, it lives as long as the app
    return leave_group0 ? nullptr : group0;
  };
  const auto group0_posted = [&] {
    async_scheduler *const g = group0_now();
    return g != nullptr && g->has_pending_ingress() && !g->pumped_elsewhere();
  };
  const auto drain_group0 = [&]() -> bool {
    async_scheduler *const g = group0_now();
    if (g == nullptr || !g->has_pending_ingress())
      return false;
    std::optional<async_scheduler::pump_owner_scope> owner;
    try {
      owner.emplace(*g);
    } catch (const std::runtime_error &e) {
      if (std::string_view(e.what()) != kPumpedElsewhereError)
        throw;
      return false;
    }
    if (g->current_pid() >= 0) {
      leave_group0 = true;
      return false;
    }
    g->drain_ingress();
    return true;
  };
  const clock::duration beat =
      std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(control.beat));
  clock::duration group0_wait = beat;

  try {
    bool poll_all = false; // the last wait ran its whole beat: look at every running program
    for (;;) {
      for (std::size_t k = 0; k < slots.size(); ++k)
        if (slots[k].pid < 0 && !slots[k].queue.empty())
          start(k);
      if (std::none_of(slots.begin(), slots.end(), [](const slot &s) { return s.pid >= 0; }))
        break;
      bool did = drain_group0();
      group0_wait = did ? clock::duration(std::chrono::milliseconds(1))
                        : std::min<clock::duration>(group0_wait * 2, beat);
      // The host queue's entries (host bodies, the on_ends' marks), and at no workers the groups'
      // pumps; then the groups that failed (their processes killed with "internal error").
      did = pool.pump_host(kHostSlice) || did;
      for (exec_group *g : pool.take_failed())
        for (slot &s : slots)
          if (s.group == g) {
            s.failed = true;
            s.next_look = clock::time_point::min();
          }
      const bool close_now = closing.load(std::memory_order_acquire);
      const clock::time_point now = clock::now();
      for (std::size_t k = 0; k < slots.size(); ++k) {
        slot &s = slots[k];
        const bool ended = ends->ended[k].exchange(false, std::memory_order_acq_rel);
        if (s.pid < 0)
          continue;
        if (close_now) {
          close_slot(s);
          did = true;
        } else if (ended || poll_all || now >= s.next_look) {
          did = look(s) || did;
        }
      }
      poll_all = false;
      if (did || group0_posted())
        continue;
      // Nothing to do: wait for work (an entry, a group this thread pumps), until the next look,
      // group 0's wait, or the beat. A wait that ran its whole beat looks at every program next.
      clock::time_point until = time_after(now, control.beat);
      bool whole_beat = true;
      const auto sooner = [&](clock::time_point t) {
        if (t < until) {
          until = t;
          whole_beat = false;
        }
      };
      if (group0_now() != nullptr)
        sooner(now + group0_wait);
      for (const slot &s : slots)
        if (s.pid >= 0)
          sooner(s.next_look);
      control.host_waits.fetch_add(1, std::memory_order_relaxed);
      const double left = std::chrono::duration<double>(until - clock::now()).count();
      if (!pool.wait_for_work(std::max(0.0, left)) && whole_beat)
        poll_all = true;
    }
  } catch (...) {
    // As run_batch's catch: no worker pumps a group once they are detached; what runs is killed,
    // no kernel outlives the batch, and the processes are reaped.
    att.detach_all();
    for (slot &s : slots)
      if (s.pid >= 0)
        try {
          s.impl->sched.kill(s.pid);
        } catch (...) {
        }
    for (Exec *e : execs)
      e->impl_->host->wait_idle();
    for (const slot &s : slots)
      for (exec_group *g : s.spawn_groups)
        g->host().wait_idle();
    for (slot &s : slots)
      if (s.pid >= 0)
        try {
          reap(s);
        } catch (...) {
        }
    throw;
  }
  // Every program has ended. Its groups detached (this thread their only driver again), no kernel
  // of the batch outlives it, and the spawn sets' ended children go, as run_batch's last reap: a
  // throw there is logged, never the outcomes'.
  att.detach_all();
  for (Exec *e : execs)
    e->impl_->host->wait_idle();
  for (const slot &s : slots)
    for (exec_group *g : s.spawn_groups)
      g->host().wait_idle();
  try {
    for (const slot &s : slots)
      for (exec_group *g : s.spawn_groups)
        for (const process_info &info : g->sched().list_processes())
          if (is_finished(info.status))
            g->sched().reap(info.pid);
  } catch (...) {
    std::string what = "an unknown error";
    try {
      throw;
    } catch (const std::exception &e) {
      what = e.what();
    } catch (...) {
    }
    try {
      app.log(1, "pycvc.ExecPool: reaping its spawn groups' ended children: " + what);
    } catch (...) {
    }
  }
  return out;
}

} // namespace pycvc
