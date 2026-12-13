"""Print synthetic report input. No counters, images or events are device observations."""
import json
from zipfile import ZipFile

from energy import EVIDENCE, HZ, SECOND


def make_example():
    with ZipFile(EVIDENCE) as archive:
        package = archive.read("archive.sha256").decode().split()[0]
    conditions = "Synthetic 2x display, 60 Hz, AC, fixed thermal state"
    plan = dict(scope="controlled", package=package, device="Synthetic Mac", conditions=conditions,
                replay="first-room test inputs", quality="layout and colors match, coarser diagonals allowed",
                instrument="synthetic cumulative meter", domain="whole-system", resolution_j=.001,
                error_j=.002, alignment="shared marker clock", uncertainty_ns=1000,
                boundary="accepted present submission", trace="synthetic success events", power_limit_w=10,
                windows={
                    "authored": dict(start="door", end="switch on", ticks=60),
                    "stationary": dict(start="pause at switch", end="resume at switch", ticks=0, duration_ns=SECOND),
                    "wide": dict(start="wide entry", end="exit open", ticks=60),
                })
    idle = dict(range_ns=[0, SECOND], counter_j=[0, 2], conditions=conditions, game_closed=True)

    def run(size, authored, wide, stationary, count=HZ):
        windows = {}
        before = 0
        for index, (name, energy) in enumerate(zip(plan["windows"], (authored, stationary, wide)), 1):
            expected = plan["windows"][name]
            start = index * 2 * SECOND
            end = start + SECOND
            # Full has faster GPU samples even where half uses less energy.
            gpu_ns = (2 if size == "full" else 3) * 1_000_000
            events = [[start + (2 * i + 1) * SECOND // (2 * count), gpu_ns]
                      for i in range(count) if name != "stationary"]
            windows[name] = dict(range_ns=[start, end], counter_j=[before, before + energy],
                                 coverage_ns=[start - SECOND // 2, end + SECOND // 2], lost_events=0,
                                 markers=[expected["start"], expected["end"]], ticks=expected["ticks"],
                                 events=events, quality=True, screenshot=f"synthetic-{size}-{name}", resumed=True)
            before += energy
        return dict(setting=size, replay=plan["replay"], conditions=conditions, complete=True, windows=windows)

    short = run("half", 3, 3, 3)
    short["windows"]["wide"]["ticks"] -= 1
    return dict(plan=plan, idle=idle, blocks=[
        [run("full", 11, 6, 5), run("half", 5, 11, 4)],
        [run("half", 6, 11, 4), run("full", 11, 5, 5, count=59)],
        [run("full", 11, 6, 5)],
        [short, run("full", 11, 6, 5)],
    ])


if __name__ == "__main__":
    print(json.dumps(make_example(), indent=2))
