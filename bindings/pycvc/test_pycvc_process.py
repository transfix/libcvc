"""pycvc's cvc::process::run (inc/cvc/core/process.h): a program run to completion with no shell.
  * RunRequest (keywords, paths as str or os.PathLike, input as bytes or str, env as a dict and the
    whole environment), RunResult (out and err as bytes, the exit code, the signal);
  * exit codes, stdin, the working folder, output cut at max_output, a program that is not there;
  * the timeout and a stop callable each stop the program; on_start gets its pid; an exception from
    stop is raised once the program has ended;
  * the GIL is released while it runs; process_find_program and process_can_run.
The program run is this interpreter (sys.executable), so the test runs wherever it does.
"""

import os
import sys
import tempfile
import threading
import time
from pathlib import Path

import pycvc

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


if not pycvc.process_can_run():
    print("SKIP test_pycvc_process: this build cannot run programs")
    sys.exit(0)

# What the interpreter needs to start (a cvcpkg Python finds its libpython through
# LD_LIBRARY_PATH), and nothing else of this process's.
NEEDED = ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "PATH", "SYSTEMROOT", "PYTHONHOME")
BASE_ENV = {k: os.environ[k] for k in NEEDED if k in os.environ}
os.environ["CVC_ONLY_IN_THE_PARENT"] = "1"


def python(code, **fields):
    fields.setdefault("env", BASE_ENV)
    return pycvc.RunRequest(program=sys.executable, args=["-c", code], **fields)


# ── the structs ────────────────────────────────────────────────────────────────────────────────
req = pycvc.RunRequest()
check(req.program == "" and req.args == () and req.input == b"" and req.env == []
      and req.cwd == "" and req.timeout == 30 and req.max_output == 1 << 20
      and req.kill_grace == 2, "RunRequest's defaults are C++'s")
req = pycvc.RunRequest(program=Path(sys.executable), args=["-c", "pass"], input="text",
                       env={"A": "1", "B": "2"}, cwd=Path(tempfile.gettempdir()), timeout=5)
check(req.program == sys.executable and req.args == ("-c", "pass") and req.input == b"text"
      and sorted(req.env) == [("A", "1"), ("B", "2")] and req.timeout == 5,
      "keywords; a Path, a str input and a dict env")
req.env = [("C", "3")]
check(req.env == [("C", "3")], "env from pairs")
try:
    pycvc.RunRequest(programme="x")
    check(False, "an unknown keyword is refused")
except TypeError:
    check(True, "an unknown keyword is refused")

# ── exit codes, output, stdin, env, cwd ───────────────────────────────────────────────────────
r = pycvc.process_run(python(
    "import os, sys; sys.stdout.write('out:' + os.environ.get('CVC_PROBE', '-') + ':'"
    " + os.environ.get('CVC_ONLY_IN_THE_PARENT', 'absent')); sys.stderr.write('err'); sys.exit(3)",
    env=dict(BASE_ENV, CVC_PROBE="42")))
check(isinstance(r, pycvc.RunResult) and r.started and r.pid > 0 and r.code == 3
      and r.signal == "" and not r.timed_out and not r.stopped and r.error == "", f"exit 3: {r!r}")
check(r.out == b"out:42:absent" and r.err == b"err",
      f"out and err are bytes; env is the whole environment: {r.out!r} {r.err!r}")
r = pycvc.process_run(python("pass"))
check(r.code == 0 and r.out == b"" and r.ms >= 0, "exit 0")

data = bytes(range(256)) * 4
r = pycvc.process_run(python(
    "import sys; d = sys.stdin.buffer.read(); sys.stdout.buffer.write(d[::-1])", input=data))
check(r.code == 0 and r.out == data[::-1], "stdin in, stdout out, any bytes")

with tempfile.TemporaryDirectory() as d:
    r = pycvc.process_run(python("import os; print(os.getcwd(), end='')", cwd=d))
    check(r.code == 0 and os.path.samefile(r.out.decode(), d), f"cwd: {r.out!r}")

r = pycvc.process_run(python("import sys; sys.stdout.write('x' * 100000)", max_output=100))
check(r.code == 0 and r.out == b"x" * 100 and r.out_truncated and not r.err_truncated,
      "output past max_output is cut and drained")

r = pycvc.process_run(pycvc.RunRequest(program=os.path.join(tempfile.gettempdir(),
                                                            "cvc-no-such-program-here")))
check(not r.started and r.error, f"a program that is not there does not start: {r.error!r}")

if sys.platform != "win32":
    r = pycvc.process_run(python("import os, signal; os.kill(os.getpid(), signal.SIGKILL)"))
    check(r.code == -1 and r.signal == "SIGKILL", f"ended by a signal: {r!r}")

# ── the timeout, stop, on_start ──────────────────────────────────────────────────────────────
t0 = time.monotonic()
r = pycvc.process_run(python("import time; time.sleep(30)", timeout=0.5))
check(r.timed_out and not r.stopped and r.code == -1 and time.monotonic() - t0 < 10,
      f"stopped at its timeout: {r!r}")
if sys.platform != "win32":
    check(r.signal == "SIGTERM", f"by SIGTERM first: {r.signal}")

t0 = time.monotonic()
pids = []
r = pycvc.process_run(python("import time; time.sleep(30)"),
                      stop=lambda: time.monotonic() - t0 > 0.3, on_start=pids.append)
check(r.stopped and not r.timed_out and time.monotonic() - t0 < 10, f"stop said so: {r!r}")
check(pids == [r.pid], f"on_start got its pid: {pids} {r.pid}")


class Halt(Exception):
    pass


def raising_stop():
    if time.monotonic() - t0 > 0.2:
        raise Halt("from stop")
    return False


t0 = time.monotonic()
try:
    pycvc.process_run(python("import time; time.sleep(30)"), stop=raising_stop)
    check(False, "stop's exception is raised")
except Halt:
    check(time.monotonic() - t0 < 10, "stop's exception stopped the program, then was raised")


def raising_start(pid):
    raise Halt(f"from on_start {pid}")


t0 = time.monotonic()
try:
    pycvc.process_run(python("import time; time.sleep(30)"), on_start=raising_start)
    check(False, "on_start's exception is raised")
except Halt as e:
    check("on_start" in str(e) and time.monotonic() - t0 < 10,
          "on_start's exception stopped the program, then was raised")
try:
    pycvc.process_run(python("pass"), stop=1)
    check(False, "stop must be callable")
except TypeError:
    check(True, "stop must be callable")

# ── the GIL ───────────────────────────────────────────────────────────────────────────────────
ticks = [0]
done = threading.Event()


def ticker():
    while not done.is_set():
        ticks[0] += 1
        time.sleep(0.001)


th = threading.Thread(target=ticker)
th.start()
r = pycvc.process_run(python("import time; time.sleep(0.5)"))
done.set()
th.join()
check(r.code == 0 and ticks[0] > 50, f"another thread ran while it did ({ticks[0]} ticks)")

# ── find_program ─────────────────────────────────────────────────────────────────────────────
exe_dir, exe_name = os.path.split(sys.executable)
found = pycvc.process_find_program(exe_name, exe_dir)
check(found is not None and os.path.samefile(found, sys.executable), f"find_program: {found}")
check(pycvc.process_find_program("cvc-no-such-program-here", exe_dir) is None,
      "find_program: None when it is not there")

print(f"ok test_pycvc_process ({checks} checks)")
