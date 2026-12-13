"""Recompute the available pacing evidence from the original #1510 archive."""
import csv
import gzip
import io
from zipfile import ZipFile

from analyze import FRAMES, SEGMENTS, percentile
from energy import EVIDENCE, HZ, SECOND, SETTINGS, require


def audit():
    with ZipFile(EVIDENCE) as archive:
        require(archive.testzip() is None, "Restore the intact #1510 measurement archive")
        yield archive.read("archive.sha256").decode().strip()
        yield "Setting | Hold | Intervals | Seconds | Return Hz | Gap p95 ms | Gaps over budget | GPU p95 ms"
        for size in SETTINGS:
            raw = gzip.decompress(archive.read(f"{size}-timed.csv.gz"))
            rows = list(csv.DictReader(io.StringIO(raw.decode())))
            for name in SEGMENTS:
                hold = [r for r in rows if r["segment"] == name]
                require([int(r["frame"]) for r in hold] == list(range(FRAMES))
                        and all((r["timing_state"], r["arm_status"], r["query_status"]) == ("3", "0", "0")
                                for r in hold), f"Check timing coverage for {size} {name}")
                archive.getinfo(f"{size}-timed-{name}.png")
                gaps = [int(r["present_return_ns"]) for r in hold]
                seconds = sum(gaps) / SECOND
                gpu = [int(r["gpu_ns"]) for r in hold]
                yield (f"{size} | {name} | {len(gaps)} | {seconds:.3f} | {len(gaps) / seconds:.3f} | "
                       f"{percentile(gaps, .95) / 1e6:.3f} | {sum(t * HZ > SECOND for t in gaps)} | "
                       f"{percentile(gpu, .95) / 1e6:.3f}")
        yield ("Inconclusive. Relative return gaps only. Supply synchronized energy counters, "
               "idle and presentation events from repeated runs for an energy comparison.")


if __name__ == "__main__":
    print("\n".join(audit()))
