"""A Python program whose work is each frame's, under arix run --headless (ctests arix_python_frames
and arix_python_watch): its document has nothing left to run, and the run goes on until the program
closes it. `on_frame` counts twelve frames; `watch` waits for what a thread sets after a second."""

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
