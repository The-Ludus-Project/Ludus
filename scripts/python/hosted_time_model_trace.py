#!/usr/bin/env python3
"""Reproduce the GameHost timing comparison in docs/architecture/frame-update.md."""

import argparse
from dataclasses import dataclass
from fractions import Fraction

PHASE_PER_TICK = 1_000_000_000
TICK_RATE = 60
CLAMP_NS = 250_000_000
CATCH_UP_LIMIT = 4


@dataclass(frozen=True)
class Sample:
    phase: str
    timestamp_ns: int
    is_held: bool = False
    is_visible: bool = True
    is_paused: bool = False
    should_step: bool = False
    resets_input: bool = False


STRESS = (
    Sample("normal", 0),
    Sample("normal", 16_666_667),
    Sample("normal", 33_333_334),
    Sample("normal", 50_000_000),
    Sample("delayed", 350_000_000, is_held=True),
    Sample("hidden", 375_000_000, is_held=True, is_visible=False, resets_input=True),
    Sample("hidden", 475_000_000, is_held=True, is_visible=False),
    Sample("hidden", 575_000_000, is_held=True, is_visible=False),
    Sample("restore", 675_000_000, is_held=True, resets_input=True),
    Sample("restore", 675_000_001, is_held=True),
    Sample("restore", 691_666_668, is_held=True),
    Sample("pause", 700_000_000, is_paused=True, resets_input=True),
    Sample("step", 716_666_667, is_paused=True, should_step=True),
    Sample("paused again", 733_333_334, is_paused=True),
)


def steady(rate):
    return tuple(
        Sample("steady", timestamp_ns, is_held=timestamp_ns >= 25_000_000)
        for timestamp_ns in (
            (index * PHASE_PER_TICK + rate - 1) // rate for index in range(rate // 10 + 1)
        )
    )


@dataclass(frozen=True)
class Callback:
    ordinal: int
    ticks_before: int
    advances: bool
    is_held: bool


@dataclass(frozen=True)
class DisplaySample:
    sample: Sample
    callbacks: tuple
    ticks: int
    edge_tick: int
    event_count: int
    clamped_ns: int
    discarded_ticks: int
    discarded_remainder: int
    excluded_ns: int
    previous_tick: int
    alpha: Fraction

    @property
    def display_position(self):
        # One world unit of continuous motion per completed simulation tick.
        return self.previous_tick + (self.ticks - self.previous_tick) * self.alpha


def replay(samples, uses_bounded_driver):
    previous_ns = None
    has_baseline = False
    was_held = False
    is_suppressed = False
    has_pending_edge = False
    phase = ordinal = ticks = event_count = 0
    for sample in samples:
        interval_ns = 0 if previous_ns is None else sample.timestamp_ns - previous_ns
        previous_ns = sample.timestamp_ns
        if sample.resets_input:
            is_suppressed = sample.is_held
            has_pending_edge = was_held = False
        if not sample.is_held:
            is_suppressed = False
        is_held = sample.is_held and not is_suppressed
        has_pending_edge |= is_held and not was_held
        was_held = is_held

        clamped_ns = discarded_ticks = discarded_remainder = excluded_ns = edge_tick = 0
        if uses_bounded_driver:
            # One display pass per sample. The candidate calls simulation only for ticks.
            if not sample.is_visible or sample.is_paused:
                has_baseline = has_pending_edge = False
                discarded_remainder = phase
                phase = 0
                excluded_ns = interval_ns
                advance_count = int(sample.should_step)
            else:
                accepted_ns = min(interval_ns, CLAMP_NS) if has_baseline else 0
                if has_baseline:
                    clamped_ns = interval_ns - accepted_ns
                else:
                    excluded_ns = interval_ns
                has_baseline = True
                due, phase = divmod(phase + accepted_ns * TICK_RATE, PHASE_PER_TICK)
                advance_count = min(due, CATCH_UP_LIMIT)
                discarded_ticks = due - advance_count
            callback_advances = (True,) * advance_count
        else:
            # Step runs during control pumping. The usual paused Update still follows.
            callback_advances = (True, False) if sample.should_step else (not sample.is_paused,)

        callbacks = []
        for advances in callback_advances:
            callbacks.append(Callback(ordinal, ticks, advances, is_held))
            ordinal += 1
            if advances:
                ticks += 1
                if has_pending_edge:
                    edge_tick = ticks
                    event_count += 1
                    has_pending_edge = False
        previous_tick = ticks
        alpha = Fraction(0)
        if uses_bounded_driver and sample.is_visible and not sample.is_paused:
            previous_tick = max(0, ticks - 1)
            alpha = Fraction(phase, PHASE_PER_TICK)
        yield DisplaySample(sample, tuple(callbacks), ticks, edge_tick, event_count, clamped_ns,
                            discarded_ticks, discarded_remainder, excluded_ns, previous_tick, alpha)


def verify(rows, expected_ticks, expected_edge, expected_callbacks):
    actual = ([row.ticks for row in rows], [row.edge_tick for row in rows if row.edge_tick],
              [len(row.callbacks) for row in rows], rows[-1].event_count)
    expected = (expected_ticks, [expected_edge], expected_callbacks, 1)
    if actual != expected:
        raise ValueError(f"trace differs from its expected counts: {actual} != {expected}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--callbacks", action="store_true", help="emit callback inputs for a fixture replay")
    arguments = parser.parse_args()
    for workload, samples in (("stress", STRESS), ("60Hz", steady(60)), ("120Hz", steady(120))):
        for model in ("coupled", "bounded"):
            rows = list(replay(samples, uses_bounded_driver=model == "bounded"))
            if workload == "stress":
                if model == "coupled":
                    verify(rows, [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 11, 12, 12], 5,
                           [1] * 12 + [2, 1])
                else:
                    verify(rows, [0, 1, 2, 3, 7, 7, 7, 7, 7, 7, 8, 8, 9, 9], 4,
                           [0, 1, 1, 1, 4, 0, 0, 0, 0, 0, 1, 0, 1, 0])
                    if (sum(row.clamped_ns for row in rows), sum(row.discarded_ticks for row in rows),
                            sum(row.excluded_ns for row in rows[:11])) != (50_000_000, 11, 325_000_000):
                        raise ValueError("stress discard accounting differs")
            elif model == "coupled":
                edge_tick = 3 if workload == "60Hz" else 4
                verify(rows, list(range(1, len(rows) + 1)), edge_tick, [1] * len(rows))
            else:
                stride = 1 if workload == "60Hz" else 2
                verify(rows, [index // stride for index in range(len(rows))], 2,
                       [int(index > 0 and index % stride == 0) for index in range(len(rows))])
            if workload != "stress":
                expected_position = 5 if model == "bounded" else (7 if workload == "60Hz" else 13)
                if rows[-1].display_position != expected_position:
                    raise ValueError("steady cadence final display position differs")
                if workload == "120Hz" and model == "bounded":
                    if rows[1].display_position != 0 or rows[3].display_position != Fraction(1, 2):
                        raise ValueError("faster display should repeat at startup, then interpolate")
            for row in rows:
                if arguments.callbacks:
                    for callback in row.callbacks:
                        print(workload, model, callback.ordinal, callback.ticks_before,
                              int(callback.advances), int(callback.is_held))
                else:
                    print(workload, model, row.sample.phase, row.sample.timestamp_ns, len(row.callbacks),
                          f"ticks={row.ticks}", f"edge={row.edge_tick}", f"events={row.event_count}",
                          f"clamp_ns={row.clamped_ns}", f"discarded_ticks={row.discarded_ticks}",
                          f"discarded_phase={row.discarded_remainder}",
                          f"excluded_ns={row.excluded_ns}",
                          f"x={float(row.display_position):.8f}",
                          f"display=({row.previous_tick},{row.ticks})@{float(row.alpha):.8f}")


if __name__ == "__main__":
    main()
