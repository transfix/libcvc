"""A Python program whose work is each frame's, under arix run --headless (ctests arix_python_frames,
arix_python_watch and arix_python_batch): its document has nothing left to run, and the run goes on
until the program closes it. `on_frame` counts twelve frames; `watch` waits for what a thread sets
after a second. `batch` runs its frames itself, a number of them and then until it has what it wants,
and ends without closing the document: the host doesn't go on for a hook whose run is over, and a
`host.run()` after them does."""

import os
import sys
import threading
import time

from pycvc.ari import Host

host = Host()
host.load(os.path.join(os.path.dirname(os.path.abspath(__file__)), "python_frames.ari"))
seen = []


def later():
    time.sleep(1)
    host.set("go", "now")


if sys.argv[1] == "batch":

    @host.on_frame
    def step(dt):
        seen.append(dt)
        if len(seen) == 30:
            print("python_frames.py: went on to 30")
            host.request_close()

    host.run(frames=5)
    host.run(until=lambda: len(seen) >= 9)
    print(f"python_frames.py: ran {len(seen)}")
    if sys.argv[2:] == ["run"]:
        host.run()
    sys.exit(0)

if sys.argv[1] == "on_frame":

    @host.on_frame
    def frame(dt):
        seen.append(dt)
        if len(seen) == 12:
            host.request_close()

else:

    @host.watch("go")
    def went(value):
        seen.append(value)
        host.request_close()

    threading.Thread(target=later).start()

status = host.run()
print(f"python_frames.py: ended with {status} after {len(seen)}")
sys.exit(0 if status == 0 and (len(seen) == 12 or seen == ["now"]) else 3)
