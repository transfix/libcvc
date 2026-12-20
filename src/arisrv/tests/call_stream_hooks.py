"""A program with a say on byte streams, beside call rooms (ARIADNE.md 9.8.8 and 9.8.9), for the
ctest arisrvx_calls_stream_hooks (src/arisrv/CMakeLists.txt): calls_e2e.py runs arisrvx with it and
`arisrv_calls_e2e streams`.

The admit hook refuses every tag but "main-ok". Both hooks print what they are told, and the driver
checks the lines: a call room's streams are the relay's alone, so neither hook hears of the one
between the call's two members (A1 and A2), while the main room's open with the same tag is refused
and the one with "main-ok" is admitted and heard closing. It needs nothing beyond arisrvx's own
Python."""

from pycvc.ariadne import Host

host = Host()


@host.stream_admit
def admit(principal, from_pid, to_pid, tag):
    print(f"call_stream_hooks: asked {from_pid} -> {to_pid} {tag!r}", flush=True)
    if tag == "main-ok":
        return True
    return {"allow": False, "reason": f"denied {tag}"}


@host.stream_closed
def closed(stream_id, from_pid, to_pid, nbytes, code):
    print(f"call_stream_hooks: closed {from_pid} -> {to_pid} {code} ({nbytes} bytes)", flush=True)


host.run()
