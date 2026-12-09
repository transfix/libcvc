"""The relay's say on byte streams (RELAY_STREAMS.md §3, X8c; ARIADNE.md 9.8.8), for the ctests
arisrvx_stream_hooks_* (src/arigl/CMakeLists.txt): two arigl clients run stream_hooks.ari through
arisrvx with this program beside it.

@host.stream_admit admits only the tag "offer-1", from Alice's pid to Bob's, capped at RATE bytes a
second, and refuses any other tag with its own reason. @host.stream_closed checks what the relay
carried: 1 MiB of plaintext, so a little more on the wire (it is end-to-end encrypted), and no
faster than the cap (a second's worth at once, then RATE a second). Each prints a line the ctest
looks for. It needs nothing beyond arisrvx's own Python."""

import time

from pycvc.ariadne import Host

host = Host()

RATE = 512 << 10
PLAIN = 1 << 20
asked = []  # the tags asked about, in order
admitted = {}  # (from pid, to pid) -> when


@host.stream_admit
def admit(principal, from_pid, to_pid, tag):
    asked.append(tag)
    # Without host.authenticate, the opener's principal is its pid, as a call's ctx.principal is.
    who = "principal ok" if principal == {"id": from_pid, "roles": []} else f"principal {principal}"
    if tag != "offer-1":
        print(f"stream_hooks: refused {tag!r}, the stream asked about #{len(asked)}, {who}",
              flush=True)
        return {"allow": False, "reason": f"no offer {tag}"}
    admitted[(from_pid, to_pid)] = (time.monotonic(), who)
    print(f"stream_hooks: admitted {tag!r} at {RATE} bytes a second, {who}", flush=True)
    return {"rate": RATE}


@host.stream_closed
def closed(stream_id, from_pid, to_pid, nbytes, code):
    at, who = admitted.pop((from_pid, to_pid), (time.monotonic(), "not admitted"))
    took = time.monotonic() - at
    size = "size ok" if PLAIN < nbytes < PLAIN + (64 << 10) else "size wrong"
    paced = "paced" if took >= 0.8 * (nbytes - RATE) / RATE else "not paced"
    handle = "handle ok" if stream_id.startswith("rs:") and len(stream_id) == 35 else stream_id
    print(f"stream_hooks: closed {code}: {nbytes} bytes in {took:.2f} s, {size}, {paced}, "
          f"{handle}, {who}", flush=True)


host.run()
