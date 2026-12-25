"""A program that reaches the server document's world (ctest arisrvx_entities; ARIADNE_WORLDS.md
section 18.11): it spawns a vehicle through host.entities, gives it a goal and a force, and
watches the relay's holon drive it on the relay's thread, each call holding the world between
two of its steps. It reads the world from a second thread too. Then it stops the host, which stops
the relay."""

import asyncio
import threading

from pycvc.ariadne import Host

host = Host()


def where(i):
    for d in host.entities.list():
        if d["id"] == i:
            return d
    return None


async def main():
    ents = host.entities
    for _ in range(500):  # the document loads once the relay is up
        if ents.available():
            break
        await asyncio.sleep(0.01)
    assert ents.available(), "the server document's world never came up"
    i = ents.spawn("rover", controller="nav@1", at=(-60.0, 0.0, 0.0))
    assert i, ents.why()
    ents.set_goal(i, 60.0, 0.0)
    errors, reads = [], [0]
    stop = threading.Event()

    def reader():
        try:
            while not stop.is_set():
                assert len(host.entities.list()) == 1
                reads[0] += 1
        except Exception as e:  # noqa: BLE001 - reported below
            errors.append(e)

    th = threading.Thread(target=reader)
    th.start()
    start = where(i)
    for _ in range(400):
        await asyncio.sleep(0.01)
        if where(i)["x"] > start["x"] + 5.0:
            break
    moved = where(i)
    print(f"entities: the relay drove {i} from x {start['x']:.2f} to {moved['x']:.2f}", flush=True)
    ents.set_intent(i, force=(0.0, 4.0))
    for _ in range(400):
        await asyncio.sleep(0.01)
        if where(i)["y"] > moved["y"] + 0.5:
            break
    pushed = where(i)
    print(f"entities: the force pushed it from y {moved['y']:.2f} to {pushed['y']:.2f}", flush=True)
    stop.set()
    th.join()
    print(f"entities: another thread read the world {reads[0]} times, errors {errors}", flush=True)
    host.stop(0 if (moved["x"] > start["x"] + 5.0 and pushed["y"] > moved["y"] + 0.5
                    and not errors) else 1)


main_task = host.loop.create_task(main())  # kept: the loop holds a task only weakly
host.run()
