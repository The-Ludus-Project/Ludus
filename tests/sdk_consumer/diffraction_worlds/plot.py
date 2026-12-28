"""Plot the diffraction Worlds from the measured rows of ludus_sdk_diffraction_worlds --profile (requires Matplotlib)."""

import argparse
import math
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
from matplotlib import pyplot as plt

COLUMNS = ("x", "cpu_real", "cpu_imaginary", "cpu_power", "gpu_real", "gpu_imaginary", "gpu_power",
           "exact_real", "exact_imaginary", "incoherent_power")
# Where the straight ray from the source is clear, in metres on the detector.
WORLDS = (("Knife edge", ((0, 0.4),)), ("Single slit, 50 mm", ((-0.075, 0.075),)),
          ("Double slit, two 40 mm openings 200 mm apart", ((-0.36, -0.24), (0.24, 0.36))))
DETECTOR, EXACT, CONTROL = "#257de0", "#f47230", "#666666"
EXACT_STRIDE = 20


def read_profile(path):
    rows = [dict(zip(COLUMNS, map(float, line.split("profile,", 1)[1].split(",")), strict=True))
            for line in path.read_text().splitlines() if "profile," in line]
    if not rows:
        raise ValueError(f"{path} holds no profile rows. Run the consumer with --profile.")
    return rows


def compute_phase(rows, name):
    return [math.degrees(math.atan2(row[f"{name}_imaginary"], row[f"{name}_real"])) for row in rows]


def break_wraps(phases):
    """Leave a gap where the phase wraps, instead of a line across the plot."""
    return [math.nan if index and abs(phase - phases[index - 1]) > 180 else phase
            for index, phase in enumerate(phases)]


def plot_worlds(logs, output):
    figure, axes = plt.subplots(4, 1, figsize=(10, 13), sharex=True, layout="constrained",
                                gridspec_kw={"height_ratios": (1, 1, 1.2, 0.9)})
    profiles = [read_profile(log) for log in logs]
    for axis, rows, (name, bands) in zip(axes, profiles, WORLDS):
        x = [row["x"] for row in rows]
        if len(bands) == 2:
            axis.plot(x, [row["incoherent_power"] for row in rows], "--", color=CONTROL, linewidth=1.2,
                      label="Negative control: the same terms without interference")
        axis.plot(x, [row["gpu_power"] for row in rows], color=DETECTOR, linewidth=1.8,
                  label="Virtual detector graph (GPU)")
        exact = rows[::EXACT_STRIDE]
        axis.plot([row["x"] for row in exact], [row["exact_real"]**2 + row["exact_imaginary"]**2 for row in exact],
                  "o", color=EXACT, markeredgecolor="white", markersize=7, clip_on=False, zorder=3,
                  label="Exact edge fields, same model")
        axis.set_title(name, loc="left", fontweight="bold")
        axis.set_ylabel("Relative power (1)")
        axis.set_ylim(0, 1.5)
        field = max(math.hypot(row["gpu_real"] - row["cpu_real"], row["gpu_imaginary"] - row["cpu_imaginary"])
                    for row in rows)
        power = max(abs(row["gpu_power"] - row["cpu_power"]) for row in rows)
        print(f"{name}: {len(rows)} cells, largest GPU-CPU field difference {field:.3g}, power {power:.3g}")
    rows = profiles[-1]
    axes[3].plot([row["x"] for row in rows], break_wraps(compute_phase(rows, "gpu")), color=DETECTOR, linewidth=1.2)
    exact = rows[::EXACT_STRIDE]
    axes[3].plot([row["x"] for row in exact], compute_phase(exact, "exact"), "o", color=EXACT,
                 markeredgecolor="white", markersize=7, clip_on=False, zorder=3)
    axes[3].set_title("Double slit: phase of the same field", loc="left", fontweight="bold")
    axes[3].set_ylabel("Phase, exp(−ikr) (degrees)")
    axes[3].set_yticks((-180, -90, 0, 90, 180))
    axes[3].set_xlabel("x on the detector (m), at y = 0\n\n"
                       "Point source 0.5 m before and detector 1 m behind an absorbing screen, 5 mm wavelength. "
                       "UTD, one diffraction per path.\nPower and field are relative to the unobstructed source.")
    axes[3].set_xlim(-0.4, 0.4)
    for axis, (_, bands) in zip(axes, (*WORLDS, WORLDS[-1])):
        for begin, end in bands:
            axis.axvspan(begin, end, color="#f2f2f0", zorder=-2)
        axis.grid(axis="y", color="#dededa", linewidth=0.8)
        axis.set_axisbelow(True)
        axis.spines[["right", "top", "left"]].set_visible(False)
        axis.tick_params(length=0, labelbottom=True)
    handles, labels = axes[2].get_legend_handles_labels()
    handles, labels = handles[1:] + handles[:1], labels[1:] + labels[:1]
    handles.append(plt.Rectangle((0, 0), 1, 1, color="#e6e6e2"))
    labels.append("Source directly visible")
    figure.legend(handles, labels, loc="outside upper center", ncols=2, frameon=False)
    figure.savefig(output, dpi=120)
    plt.close(figure)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("knife_log", type=Path)
    parser.add_argument("single_slit_log", type=Path)
    parser.add_argument("double_slit_log", type=Path)
    parser.add_argument("output_png", type=Path)
    arguments = parser.parse_args()
    plot_worlds((arguments.knife_log, arguments.single_slit_log, arguments.double_slit_log), arguments.output_png)
