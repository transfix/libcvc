"""A Python program that ends, or raises, before its host's loop has run (ctests arix_python_ends and
ariglx_python_ends): what it wrote still comes out, a traceback too. Its argument says how: `raise`
raises, `rewrap` wraps both streams' buffers again first, as many scripts do for their encoding,
`flood` writes more than a pipe and the host hold, and `prompt` asks for a line and ends with no
chance to write any more."""

import io
import os
import sys
import threading
import time

how = (sys.argv[1:] or ["ends"])[0]
if how == "flood":
    for i in range(5000):
        print(i, "x" * 60)
    sys.exit(0)
if how == "prompt":
    print("50%", end="", flush=True)
    input("Map name: ")
    time.sleep(2)  # what it gave goes out on another thread
    os._exit(0)
if how == "rewrap":
    sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
    sys.stderr = io.TextIOWrapper(sys.stderr.buffer, encoding="utf-8", line_buffering=True)
print("a line")
print("no newline", end="")
other = threading.Thread(target=lambda: print("from a thread", file=sys.stderr))
other.start()
other.join()
if how == "raise":
    raise RuntimeError("boom")
