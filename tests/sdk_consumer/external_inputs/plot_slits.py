"""Plot the raw detector profiles from ludus_sdk_slits --profile. Requires Matplotlib."""

import argparse
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
from matplotlib import pyplot as plt

OPENINGS = (
    ("One 50 mm opening", ((-75, 75),)),
    ("Two 40 mm openings, 200 mm apart", ((-360, -240), (240, 360))),
)


def plot_slits(log, output):
    lines = log.read_text().splitlines()
    figure, axes = plt.subplots(2, 1, figsize=(10, 6), sharex=True, sharey=True, layout="constrained")
    for count, (axis, (label, bands)) in enumerate(zip(axes, OPENINGS), start=1):
        prefix = f"slit,{count},"
        rows = [tuple(map(float, line.split(prefix, 1)[1].split(","))) for line in lines if prefix in line]
        if not rows or any(first[0] >= second[0] for first, second in zip(rows, rows[1:])):
            raise ValueError(f"Expected one ordered profile for {label} in {log}")
        positions, power, reference, control, _, _ = zip(*rows, strict=True)
        x = [position * 1000 for position in positions]
        axis.plot(x, power, color="#115c91", linewidth=2, label="Mapped GPU detector")
        axis.plot(x[::4], reference[::4], "o", color="#ce5313", markeredgecolor="white", markersize=6,
                  label="Independent coherent sum", zorder=3)
        axis.plot(x, control, "--", color="#726382", linewidth=1.3, label="Without interference")
        for left, right in bands:
            axis.axvspan(left, right, color="#e1f1ea", zorder=-2)
        axis.set_title(label, loc="left", fontweight="bold")
        axis.set_ylabel("Relative power")
        axis.set_xlim(-400, 400)
        axis.set_ylim(bottom=0)
        axis.grid(axis="y", color="#dcdedf", linewidth=0.7)
        axis.set_axisbelow(True)
        axis.spines[["top", "right", "left"]].set_visible(False)
        axis.tick_params(length=0, labelbottom=True)
        error = max(abs(a - b) for a, b in zip(power, reference))
        print(f"{label}  |  {len(rows)} cells  |  Max absolute power error {error:.3g}")
    axes[-1].set_xlabel("Detector x (mm) at y = 0 and z = −1 m    •    Source z = 0.5 m    •    Wavelength 5 mm")
    handles, labels = axes[0].get_legend_handles_labels()
    figure.legend([*handles, plt.Rectangle((0, 0), 1, 1, color="#e1f1ea")], [*labels, "Direct path clear"],
                  loc="outside upper center", ncols=4, frameon=False)
    figure.savefig(output, dpi=155)
    plt.close(figure)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("output_png", type=Path)
    arguments = parser.parse_args()
    plot_slits(arguments.log, arguments.output_png)
