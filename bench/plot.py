#!/usr/bin/env python3
"""Draws the figures for README.md and the report, and writes the tables.

    python3 bench/plot.py bench/results/<run id>

Reads only what bench/run_bench.py has written there: the raw frames of the latency probe and
summary.json. Writes figures/*.png and tables.md into the same folder. Figures for which there are no
results are left out.

Every number is the median of several runs, and every error bar goes from the smallest run to the
largest (docs/BENCHMARKING.md).
"""

import argparse
import json
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")  # writes files, needs no screen

import matplotlib.pyplot as plt
import numpy as np
import pandas as pd
from matplotlib.patches import PathPatch
from matplotlib.path import Path as Shape

# One colour for each way to run the system, the same in every figure and in the GUI.
NAMES = {
    "default": "Linux default",
    "optimized": "Headroom",
    "floor": "Best possible (real-time probe)",
}
COLORS = {"default": "#f47230", "optimized": "#257de0", "floor": "#8f8f8f"}
INK, SOFT, GRID, AXIS = "#191919", "#666666", "#e7e7e7", "#c2c2c2"

SCENARIOS = {
    "loaded": "2 CPU-bound jobs per CPU",
    "loaded-spare": "the same, 1 CPU left to the host",
    "compile": "make -j (compiling)",
    "mixed": "CPU-bound and file I/O jobs",
    "idle": "no other work",
}
# The parts of the optimizer, each added to the ones before.
PARTS = {
    "default": "Linux default",
    "nice-only": "nice",
    "nice-batch": "+ SCHED_BATCH",
    "optimized": "+ cgroup (= Headroom)",
    "reserve-core": "+ reserved CPU",
}
PERCENTILES = ("p50", "p95", "p99")
TIMELINE_WINDOWS = 6  # for each time that the optimizer is on or off

plt.rcParams.update({
    "figure.dpi": 100, "savefig.dpi": 200, "font.size": 9.5, "axes.titlesize": 10.5,
    "axes.titleweight": "bold", "axes.titlelocation": "left", "text.color": INK,
    "axes.labelcolor": SOFT, "axes.edgecolor": AXIS, "xtick.color": SOFT, "ytick.color": SOFT,
    "axes.linewidth": 0.8, "axes.spines.top": False, "axes.spines.right": False,
    "axes.axisbelow": True, "grid.color": GRID, "grid.linewidth": 0.8, "legend.frameon": False,
    "xtick.major.size": 0, "ytick.major.size": 0, "lines.linewidth": 1.6,
    "lines.solid_capstyle": "round",
})


class Results:
    """One results folder."""

    def __init__(self, folder):
        self.folder = folder
        self.summary = json.loads((folder / "summary.json").read_text())
        self.env = json.loads((folder / "env.json").read_text())

    def modes(self, scenario):
        return self.summary["scenarios"].get(scenario, {})

    def has(self, scenario, *modes):
        return all(mode in self.modes(scenario) for mode in modes)

    def numbers(self, scenario, mode, *keys):
        """(median, smallest, largest) of one number over all runs."""
        result = []
        for which in ("median", "min", "max"):
            value = self.modes(scenario)[mode][which]
            for key in keys:
                value = value[key]
            result.append(value)
        return tuple(result)

    def frames(self, scenario, mode):
        """The raw frames of every run, without the warm-up."""
        warmup = self.summary["warmup_s"] * 1000000 // self.summary["probe"]["period_us"]
        return [pd.read_csv(self.folder / run["csv"]).iloc[warmup:]
                for run in self.modes(scenario)[mode]["runs"]]


def throughput_key(numbers):
    return next((key for key in ("cpu_units_per_s", "files_per_s") if key in numbers), None)


def in_ms(numbers):
    return tuple(value / 1000 for value in numbers)


def short(value):
    """Two digits after the point only for small numbers."""
    return f"{value:.1f}" if value >= 1 else f"{value:.2f}"


# ---- parts of a figure ----


def horizontal_bar(ax, y, numbers, color, thickness=0.22):
    """A bar from 0 to the median with a rounded end, and a line from the smallest to the largest run.
    The limits of the axes must be final. Returns where the label may start."""
    value, low, high = numbers
    x_unit, y_unit = np.abs(np.diff(ax.transData.transform([(0, 0), (1, 1)]), axis=0))[0]
    radius = min(3 * ax.figure.dpi / 72, value * x_unit)
    rx, ry = radius / x_unit, min(radius / y_unit, thickness / 2)
    top, bottom = y + thickness / 2, y - thickness / 2
    move, line, curve = Shape.MOVETO, Shape.LINETO, Shape.CURVE3
    outline = [((0, bottom), move), ((value - rx, bottom), line), ((value, bottom), curve),
               ((value, bottom + ry), curve), ((value, top - ry), line), ((value, top), curve),
               ((value - rx, top), curve), ((0, top), line), ((0, bottom), Shape.CLOSEPOLY)]
    points, codes = zip(*outline)
    ax.add_patch(PathPatch(Shape(points, codes), facecolor=color, edgecolor="none"))
    ax.plot([low, high], [y, y], color=INK, linewidth=1, solid_capstyle="butt")
    return max(value, high)


def label_bar(ax, x, y, text):
    ax.annotate(text, (x, y), xytext=(5, 0), textcoords="offset points", va="center", color=INK,
                fontsize=9)


def grouped_bars(ax, groups, modes, numbers, unit):
    """For each group one bar per mode. numbers(group, mode) gives (median, smallest, largest)."""
    table = {(group, mode): numbers(group, mode) for group in groups for mode in modes}
    ax.set_xlim(0, 1.16 * max(high for _, _, high in table.values()))
    ax.set_ylim(len(groups) - 0.45, -0.55)
    ax.set_yticks(range(len(groups)), groups.values(), color=INK)
    ax.grid(axis="x")
    ax.spines["left"].set_visible(False)
    for row, group in enumerate(groups):
        for i, mode in enumerate(modes):
            y = row + (i - (len(modes) - 1) / 2) * 0.26
            end = horizontal_bar(ax, y, table[group, mode], COLORS[mode])
            label_bar(ax, end, y, short(table[group, mode][0]))
    ax.set_xlabel(unit)


THIN_LINE = plt.Line2D([], [], color=INK, linewidth=0.9, solid_capstyle="butt")
RANGE = (THIN_LINE, "smallest to largest run")


def legend(figure, modes, *others):
    """Which colour is which way to run the system, and what are the other marks?"""
    marks = [(plt.Line2D([], [], color=COLORS[mode], linewidth=6, solid_capstyle="butt"), NAMES[mode])
             for mode in modes] + list(others)
    handles, names = zip(*marks)
    figure.legend(handles, names, loc="upper left",
                  ncols=len(handles), bbox_to_anchor=(0.005, 0.995), handlelength=1,
                  handletextpad=0.6, columnspacing=1.4)


def known(results, scenario):
    """The modes of a scenario that the figures compare."""
    return [mode for mode in NAMES if results.has(scenario, mode)]


# ---- the figures ----


def draw_percentiles(results):
    """How late is the interactive program, and how much of that is the wait for a CPU?"""
    modes = known(results, "loaded")
    figure, axes = plt.subplots(1, 2, figsize=(7.6, 3.3))
    figure.subplots_adjust(left=0.07, right=0.98, top=0.8, bottom=0.14, wspace=0.18)
    for ax, column, title in ((axes[0], "lateness_us", "Lateness of a frame"),
                              (axes[1], "runq_us", "of that: wait in the run queue")):
        grouped_bars(ax, {p: p for p in PERCENTILES}, modes,
                     lambda p, mode, column=column: in_ms(
                         results.numbers("loaded", mode, column, p)), "ms")
        ax.set_title(title)
    legend(figure, modes, RANGE)
    return figure


def draw_cdf(results):
    """The distribution of all frames. The upper part is stretched, because the rare late frames are
    what the user notices."""
    modes = known(results, "loaded")
    figure, ax = plt.subplots(figsize=(7.6, 3.9))
    figure.subplots_adjust(left=0.1, right=0.98, top=0.88, bottom=0.13)
    shares = (0, 0.5, 0.9, 0.99, 0.999)
    height = {share: -np.log10(1 - share) for share in shares}
    for mode in modes:
        runs = [np.sort(run["lateness_us"].to_numpy() / 1000) for run in
                results.frames("loaded", mode)]
        for run, wide in [(run, False) for run in runs] + [(np.sort(np.concatenate(runs)), True)]:
            later = 1 - np.arange(len(run)) / len(run)  # share of frames that are at least so late
            ax.plot(np.maximum(run, 0.01), -np.log10(later), color=COLORS[mode],
                    linewidth=2 if wide else 0.7, alpha=1 if wide else 0.35)
    ax.set_xscale("log")
    ax.set_xlim(0.2, 300)
    ax.set_xticks([0.3, 1, 3, 10, 30, 100, 300], ["0.3", "1", "3", "10", "30", "100", "300"])
    ax.minorticks_off()
    ax.set_ylim(0, 3.3)
    ax.set_yticks(list(height.values()), ["0%", "50%", "90%", "99%", "99.9%"])
    ax.grid()
    ax.set_xlabel("lateness in ms (logarithmic)")
    ax.set_ylabel("share of the frames up to this lateness")
    legend(figure, modes, (THIN_LINE, "single runs"))
    return figure


def draw_parts(results):
    """Which part of the optimizer helps, and what does it cost?"""
    modes = [mode for mode in PARTS if results.has("loaded", mode)]
    names = {mode: PARTS[mode] for mode in modes}
    default = results.numbers("loaded", "default", "cpu_units_per_s")[0]
    figure, axes = plt.subplots(1, 2, figsize=(7.6, 3.1), sharey=True)
    figure.subplots_adjust(left=0.23, right=0.98, top=0.76, bottom=0.17, wspace=0.1)
    panels = (
        ("Lateness, p99", "ms", short,
         lambda mode: in_ms(results.numbers("loaded", mode, "lateness_us", "p99"))),
        ("Background throughput", "% of Linux default", "{:.0f}".format,
         lambda mode: tuple(100 * value / default for value in
                            results.numbers("loaded", mode, "cpu_units_per_s"))))
    for ax, (title, unit, text, numbers) in zip(axes, panels):
        values = [numbers(mode) for mode in modes]
        ax.set_xlim(0, 1.16 * max(high for _, _, high in values))
        ax.set_ylim(len(modes) - 0.5, -0.5)
        ax.set_yticks(range(len(modes)), names.values(), color=INK)
        ax.grid(axis="x")
        ax.spines["left"].set_visible(False)
        ax.set_title(title, pad=16)
        ax.set_xlabel(unit)
        for y, (mode, value) in enumerate(zip(modes, values)):
            color = COLORS["default" if mode == "default" else "optimized"]
            label_bar(ax, horizontal_bar(ax, y, value, color, 0.36), y, text(value[0]))
    if results.has("loaded", "floor"):
        floor = in_ms(results.numbers("loaded", "floor", "lateness_us", "p99"))[0]
        axes[0].axvline(floor, color=SOFT, linewidth=1.2, linestyle=(0, (5, 3)), zorder=1)
        axes[0].annotate(f"best possible: {floor:.1f}", (floor, 1), xytext=(4, 4),
                         textcoords="offset points", xycoords=("data", "axes fraction"),
                         color=SOFT, fontsize=8.5, va="bottom")
    legend(figure, ["default", "optimized"], RANGE)
    return figure


def draw_scenarios(results):
    """Does it work with other kinds of background load?"""
    names = {name: text for name, text in SCENARIOS.items()
             if results.has(name, "default", "optimized")}
    modes = known(results, next(iter(names)))
    figure, ax = plt.subplots(figsize=(7.6, 0.9 + 0.72 * len(names)))
    figure.subplots_adjust(left=0.31, right=0.98, top=0.9, bottom=0.12)
    grouped_bars(ax, names, modes,
                 lambda name, mode: in_ms(results.numbers(name, mode, "lateness_us", "p99")),
                 "lateness, p99, in ms")
    legend(figure, modes, RANGE)
    return figure


def p99_windows(run, frames, window_s, column):
    """Mode switching: the p99 in ms of a column in short windows, for each phase of one run."""
    for phase in run["switches"]:
        window = (frames["t_s"] - phase["t"]) // window_s
        p99 = frames[column].groupby(window).quantile(0.99) / 1000
        yield p99[(p99.index >= 0) & (p99.index < TIMELINE_WINDOWS)]


def draw_timeline(results):
    """The optimizer is switched on and off during a run. The line is the median of all runs; the middle
    half of them is in the band around it. (When the host does not run the virtual machine for a
    moment, single runs are far outside. tables.md has the largest values of all the other runs.)"""
    runs = results.modes("loaded")["switching"]["runs"]
    all_frames = results.frames("loaded", "switching")
    seconds = results.summary["duration_s"]
    length = seconds / len(runs[0]["switches"])
    window = length / TIMELINE_WINDOWS
    figure, axes = plt.subplots(2, 1, figsize=(7.6, 4.4), sharex=True)
    figure.subplots_adjust(left=0.1, right=0.98, top=0.86, bottom=0.11, hspace=0.12)
    for ax, (column, name) in zip(axes, (("lateness_us", "lateness"), ("runq_us", "run queue wait"))):
        late = [list(p99_windows(run, frames, window, column)) for run, frames in zip(runs, all_frames)]
        highest = 0
        for i, phase in enumerate(runs[0]["switches"]):
            color = COLORS["optimized" if phase["on"] else "default"]
            lines = pd.concat([run[i] for run in late], axis=1)
            low, middle, high = (lines.quantile(q, axis=1) for q in (0.25, 0.5, 0.75))
            time = i * length + (lines.index + 0.5) * window
            ax.fill_between(time, low, high, color=color, alpha=0.25, linewidth=0)
            ax.plot(time, middle, color=color, linewidth=2, marker="o", markersize=4)
            if phase["on"]:
                ax.axvspan(i * length, (i + 1) * length, color=color, alpha=0.1, linewidth=0)
            highest = max(highest, high.max())
        ax.set_xlim(0, seconds)
        ax.set_ylim(0, 1.1 * highest)
        ax.grid(axis="y")
        ax.set_ylabel(f"{name}, p99, in ms")
    for i, phase in enumerate(runs[0]["switches"]):
        axes[0].annotate("Headroom on" if phase["on"] else "Headroom off", ((i + 0.5) * length, 1),
                         xycoords=("data", "axes fraction"), xytext=(0, 5),
                         textcoords="offset points", ha="center", color=INK)
    axes[1].set_xlabel(f"time in seconds (one point for each {window:.2g} s)")
    band = (plt.Rectangle((0, 0), 1, 1, color=INK, alpha=0.2, linewidth=0), "middle half of the runs")
    legend(figure, ["default", "optimized"], *([band] if len(runs) > 1 else []))
    return figure


# ---- the tables ----


def cell(numbers, form="{:.1f}"):
    """median (smallest to largest)"""
    value, low, high = (form.format(number) for number in numbers)
    return f"{value} ({low} to {high})"


def scenario_table(results, scenario):
    lines = ["| Mode | Lateness p50 | p95 | p99 | Run-queue wait p95 | p99 | Late frames "
             "| Throughput | Daemon |", "|" + "---|" * 9]
    for mode, data in results.modes(scenario).items():
        if mode == "switching":
            continue
        row = [cell(in_ms(results.numbers(scenario, mode, "lateness_us", p))) + " ms"
               for p in PERCENTILES]
        row += [cell(in_ms(results.numbers(scenario, mode, "runq_us", p)), "{:.2f}") + " ms"
                for p in ("p95", "p99")]
        row.append(cell(results.numbers(scenario, mode, "missed_pct")) + "%")
        key = throughput_key(data["median"])
        unit = "units/s" if key == "cpu_units_per_s" else "files/s"
        row.append(f"{cell(results.numbers(scenario, mode, key), '{:.0f}')} {unit}" if key else "")
        cost = "daemon_cpu_pct"
        row.append(cell(results.numbers(scenario, mode, cost), "{:.2f}") + "% of a CPU"
                   if cost in data["median"] else "")
        lines.append(f"| {mode} | " + " | ".join(row) + " |")
    return "\n".join(lines)


def headline(results, scenario):
    """The result in one sentence (docs/BENCHMARKING.md, Reporting)."""
    before, after = (results.numbers(scenario, mode, "lateness_us", "p99")[0] / 1000
                     for mode in ("default", "optimized"))
    key = throughput_key(results.modes(scenario)["default"]["median"])
    change = ""
    if key is not None:
        old, new = (results.numbers(scenario, mode, key)[0] for mode in ("default", "optimized"))
        change = f", while the background throughput changed by {100 * (new / old - 1):+.1f}%"
    return (f"p99 lateness went from {before:.1f} ms to {after:.1f} ms "
            f"({100 * (after / before - 1):+.0f}%){change}.")


def write_tables(results, path):
    env, summary = results.env, results.summary
    runs = max(len(data["runs"]) for modes in summary["scenarios"].values()
               for data in modes.values())
    parts = [f"# Results of {results.folder.name}",
             f"{runs} runs per mode, {summary['duration_s']} s each. Every number is the median of the "
             "runs, with the smallest and the largest run in brackets.",
             f"Commit {env['commit']}, kernel {env['kernel']}, {env['cpus']} CPUs "
             f"({env['cpu_model']}), {env['virtualization']}, host: {env['host'] or 'none'}."]
    for scenario in summary["scenarios"]:
        parts.append(f"## {scenario}: {SCENARIOS.get(scenario, '')}")
        if results.has(scenario, "default", "optimized"):
            parts.append(headline(results, scenario))
        parts.append(scenario_table(results, scenario))
    if "reaction_s" in summary:
        times = summary["reaction_s"]
        parts.append("## Reaction time\n\nFrom the start of a new load until all its processes are "
                     f"demoted: median {times['median']:.2f} s, at most {times['max']:.2f} s "
                     f"({len(times['runs'])} times).")
    path.write_text("\n\n".join(parts) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("folder", type=Path, help="a folder in bench/results/")
    args = parser.parse_args()
    if not (args.folder / "summary.json").exists():
        print(f"plot: {args.folder} has no summary.json", file=sys.stderr)
        return 1
    results = Results(args.folder)
    figures = {
        "percentiles": (draw_percentiles, results.has("loaded", "default", "optimized")),
        "cdf": (draw_cdf, results.has("loaded", "default", "optimized")),
        "parts": (draw_parts, results.has("loaded", "default", "optimized", "nice-only")),
        "scenarios": (draw_scenarios, results.has("compile", "default", "optimized")),
        "timeline": (draw_timeline, results.has("loaded", "switching")),
    }
    (args.folder / "figures").mkdir(exist_ok=True)
    for name, (draw, possible) in figures.items():
        if possible:
            path = args.folder / "figures" / f"{name}.png"
            draw(results).savefig(path)
            print(path)
    write_tables(results, args.folder / "tables.md")
    print(args.folder / "tables.md")
    return 0


if __name__ == "__main__":
    sys.exit(main())
