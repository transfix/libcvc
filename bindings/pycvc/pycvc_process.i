// pycvc_process.i — cvc::process::run (inc/cvc/core/process.h): a program run to completion with
// no shell, as Python's subprocess.run(capture_output=True) runs one, in pycvc as it is in C++.
//
// NAMES. The namespace is a prefix, since pycvc.process is state_exec's: RunRequest, RunResult,
// process_run, process_find_program, process_can_run. What Python needs beyond the C++, no more:
//
//  * PATHS. RunRequest.program and .cwd take a str or an os.PathLike and read as str (UTF-8, as
//    process::path_utf8 writes a path). program is never looked up: process_find_program does that.
//  * BYTES. RunRequest.input takes bytes, a bytes-like object or a str (sent as UTF-8);
//    RunResult.out and .err read as bytes.
//  * ENV. RunRequest.env takes a dict or (name, value) pairs and reads as a list of tuples. It is
//    the program's whole environment, as in C++: nothing of this process's is passed unless it is
//    there.
//  * process_run(req, stop=None, on_start=None) releases the GIL while the program runs. `stop`,
//    a callable asked about every 20 ms (true stops the program), and `on_start(pid)` take the GIL
//    for their call. An exception from either stops the program and is raised once it has ended.
//  * process_find_program(name, path_list) is None where C++ returns an empty path.
//
// %include'd from pycvc.i. NOTE: a SWIG interface file — do NOT run clang-format.

%{
#include <cvc/core/process.h>

#include <atomic>
#include <string>
#include <utility>
#include <vector>
%}

PYCVC_DEFAULT_EXCEPTION

%include <std_pair.i>

namespace std {
  %template(process_env_entry) pair<string, string>;
  %template(process_env) vector<pair<string, string> >;
}

%naturalvar cvc::process::RunRequest::args;
%rename(RunRequest) cvc::process::RunRequest;
%rename(RunResult) cvc::process::RunResult;

namespace cvc {
namespace process {
// The members that cross as they are; program, cwd, input, env, out and err are below.
struct RunRequest {
  std::vector<std::string> args;
  double timeout;
  std::size_t max_output;
  double kill_grace;
};
struct RunResult {
  bool started;
  std::string error;
  long long pid;
  long long code;
  std::string signal;
  bool out_truncated;
  bool err_truncated;
  bool timed_out;
  bool stopped;
  double ms;
};
} // namespace process
} // namespace cvc

%extend cvc::process::RunRequest {
  std::string _get_program() const { return cvc::process::path_utf8($self->program); }
  void _set_program(const std::string &p) { $self->program = cvc::process::utf8_path(p); }
  std::string _get_cwd() const { return cvc::process::path_utf8($self->cwd); }
  void _set_cwd(const std::string &p) { $self->cwd = cvc::process::utf8_path(p); }
  PyObject *_get_input() const {
    return PyBytes_FromStringAndSize($self->input.data(),
                                     static_cast<Py_ssize_t>($self->input.size()));
  }
  void _set_input(std::string_view bytes) { $self->input.assign(bytes.data(), bytes.size()); }
  std::vector<std::pair<std::string, std::string> > _get_env() const { return $self->env; }
  void _set_env(const std::vector<std::pair<std::string, std::string> > &env) { $self->env = env; }
  %pythoncode %{
    program = property(_get_program, lambda self, v: self._set_program(_process_fspath(v)),
                       doc="The program: an absolute path, never looked up.")
    cwd = property(_get_cwd, lambda self, v: self._set_cwd(_process_fspath(v)),
                   doc="Its working folder; empty: this process's.")
    input = property(_get_input, _set_input, doc="Written to its stdin, which is then closed.")
    env = property(lambda self: list(self._get_env()),
                   lambda self, v: self._set_env(
                       list(v.items()) if isinstance(v, dict) else list(v)),
                   doc="Its whole environment: a dict or (name, value) pairs.")
  %}
}

%extend cvc::process::RunResult {
  PyObject *_get_out() const {
    return PyBytes_FromStringAndSize($self->out.data(), static_cast<Py_ssize_t>($self->out.size()));
  }
  PyObject *_get_err() const {
    return PyBytes_FromStringAndSize($self->err.data(), static_cast<Py_ssize_t>($self->err.size()));
  }
  %pythoncode %{
    out = property(_get_out, doc="What it wrote to stdout (bytes), cut at max_output.")
    err = property(_get_err, doc="What it wrote to stderr (bytes), cut at max_output.")

    def __repr__(self):
        return (f"RunResult(started={self.started}, code={self.code}, signal={self.signal!r}, "
                f"timed_out={self.timed_out}, stopped={self.stopped}, error={self.error!r}, "
                f"ms={self.ms:.1f})")
  %}
}

%inline %{
// process::run with Python's stop and on_start: the program runs with the GIL released, and each
// callable takes it for its call. The first exception either raises stops the program and is
// raised once it has ended.
PyObject *process_run(const cvc::process::RunRequest &req, PyObject *stop = nullptr,
                      PyObject *on_start = nullptr) {
  if (stop == Py_None)
    stop = nullptr;
  if (on_start == Py_None)
    on_start = nullptr;
  if ((stop && !PyCallable_Check(stop)) || (on_start && !PyCallable_Check(on_start))) {
    PyErr_SetString(PyExc_TypeError, "process_run: stop and on_start must be callables or None");
    return nullptr;
  }
  struct raised {
    PyObject *type = nullptr, *value = nullptr, *tb = nullptr;
    std::atomic<bool> any{false};
    void fetch() { // with the GIL
      if (!any.exchange(true))
        PyErr_Fetch(&type, &value, &tb);
      else
        PyErr_Clear();
    }
  } err;
  std::function<bool()> stop_fn;
  if (stop || on_start)
    stop_fn = [&]() {
      if (err.any.load())
        return true;
      if (!stop)
        return false;
      PyGILState_STATE g = PyGILState_Ensure();
      bool yes = false;
      PyObject *r = PyObject_CallNoArgs(stop);
      const int t = r ? PyObject_IsTrue(r) : -1;
      Py_XDECREF(r);
      if (t < 0) {
        err.fetch();
        yes = true;
      } else {
        yes = t != 0;
      }
      PyGILState_Release(g);
      return yes;
    };
  std::function<void(long long)> start_fn;
  if (on_start)
    start_fn = [&](long long pid) {
      PyGILState_STATE g = PyGILState_Ensure();
      PyObject *r = PyObject_CallFunction(on_start, "L", pid);
      if (r == nullptr)
        err.fetch();
      Py_XDECREF(r);
      PyGILState_Release(g);
    };
  cvc::process::RunResult result;
  try {
    pycvc::gil_release nogil;
    result = cvc::process::run(req, stop_fn, start_fn);
  } catch (const std::exception &e) {
    if (err.any.load()) {
      Py_XDECREF(err.type);
      Py_XDECREF(err.value);
      Py_XDECREF(err.tb);
    }
    PyErr_SetString(PyExc_RuntimeError, e.what());
    return nullptr;
  }
  if (err.any.load()) {
    PyErr_Restore(err.type, err.value, err.tb);
    return nullptr;
  }
  return SWIG_NewPointerObj(new cvc::process::RunResult(std::move(result)),
                            SWIGTYPE_p_cvc__process__RunResult, SWIG_POINTER_OWN);
}

// process::find_program: the program's absolute path, or None where C++ returns an empty one.
PyObject *process_find_program(const std::string &name, const std::string &path_list) {
  const std::filesystem::path p = cvc::process::find_program(name, path_list);
  if (p.empty())
    Py_RETURN_NONE;
  const std::string s = cvc::process::path_utf8(p);
  return PyUnicode_DecodeUTF8(s.data(), static_cast<Py_ssize_t>(s.size()), "surrogateescape");
}

// process::can_run: whether this build runs programs (false in a browser or WASI build).
bool process_can_run() { return cvc::process::can_run(); }
%}

%pythoncode %{
def _process_fspath(v):
    import os

    v = os.fspath(v)
    return os.fsdecode(v) if isinstance(v, bytes) else v


_net_keywords(RunRequest)
%}
