"""A Python program that ends, or raises, before its host's loop has run (ctests arix_python_ends and
ariglx_python_ends): what it wrote still comes out, a traceback too. `raise` as its argument raises."""

import sys
import threading

print("a line")
print("no newline", end="")
other = threading.Thread(target=lambda: print("from a thread", file=sys.stderr))
other.start()
other.join()
if sys.argv[1:] == ["raise"]:
    raise RuntimeError("boom")
