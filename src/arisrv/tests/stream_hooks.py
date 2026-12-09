"""The relay's say on byte streams (RELAY_STREAMS.md §3, X8c; ARIADNE.md 9.8.8), for the ctests
arisrvx_stream_hooks_* (src/arigl/CMakeLists.txt): two arigl clients run stream_hooks.ari through
arisrvx with this program beside it, and --auth-timeout 1.

The admit hook admits only the tag "offer-1", capped at RATE bytes a second. Every other tag is
refused, each its own way:

  no-such-offer  {"allow": False, "reason": ...}: refused with that reason
  reason-only    {"reason": ...} with no "allow": a dict admits only with "allow": True
  raise          the hook raises
  raise-async    the coroutine the hook hands back raises
  bad-answer     an answer that is none of True, False, None or a dict
  slow           the coroutine the hook hands back answers after --auth-timeout

The closed hook checks what the relay carried for offer-1: 1 MiB of plaintext, so a little more on
the wire (it is end-to-end encrypted), and no faster than the cap (a second's worth at once, then
RATE a second). It also prints the tags asked about, in order, so the ctest sees that each was
asked once. Each prints a line the ctest looks for. It needs nothing beyond arisrvx's own Python."""

import asyncio
import time

from pycvc.ariadne import Host

host = Host()

RATE = 512 << 10
PLAIN = 1 << 20
asked = []  # the tags asked about, in order
admitted = {}  # (from pid, to pid) -> when


async def _raises():
    await asyncio.sleep(0)
    raise RuntimeError("the hook raised after it awaited (on purpose)")


async def _slow():
    await asyncio.sleep(3)  # past --auth-timeout 1
    return True


@host.stream_admit
def admit(principal, from_pid, to_pid, tag):
    """A plain function: it raises itself for "raise", and hands back a coroutine (which the host
    awaits) for "raise-async" and "slow"."""
    asked.append(tag)
    # Without host.authenticate, the opener's principal is its pid, as a call's ctx.principal is.
    who = "principal ok" if principal == {"id": from_pid, "roles": []} else f"principal {principal}"
    print(f"stream_hooks: asked about {tag!r}, {who}", flush=True)
    if tag == "offer-1":
        admitted[(from_pid, to_pid)] = (time.monotonic(), who)
        return {"allow": True, "rate": RATE}
    if tag == "reason-only":
        return {"reason": "a dict without allow refuses"}
    if tag == "raise":
        raise RuntimeError("the hook raised (on purpose)")
    if tag == "raise-async":
        return _raises()
    if tag == "bad-answer":
        return "yes"
    if tag == "slow":
        return _slow()
    return {"allow": False, "reason": f"no offer {tag}"}


@host.stream_closed
def closed(stream_id, from_pid, to_pid, nbytes, code):
    at, who = admitted.pop((from_pid, to_pid), (time.monotonic(), "not admitted"))
    took = time.monotonic() - at
    size = "size ok" if PLAIN < nbytes < PLAIN + (64 << 10) else "size wrong"
    paced = "paced" if took >= 0.8 * (nbytes - RATE) / RATE else "not paced"
    handle = "handle ok" if stream_id.startswith("rs:") and len(stream_id) == 35 else stream_id
    print(f"stream_hooks: closed {code}: {nbytes} bytes in {took:.2f} s, {size}, {paced}, "
          f"{handle}, {who}; asked about {asked}", flush=True)


host.run()
