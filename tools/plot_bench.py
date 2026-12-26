"""Plot Google Benchmark throughput results (BM_Throughput_* benchmarks).

Reads raw results (console text logs saved with --benchmark_report_aggregates_only,
or JSON written with --benchmark_out=<file> --benchmark_out_format=json) and
writes one SVG per metric. Every invocation is drawn as its own line, never
averaged with the others, so run-to-run spread stays visible. Points whose
coefficient of variation is >= 5% are drawn hollow (the ⚠ rule of
docs/benchmark-setup.md).

Usage (from the repo root, with the venv active):
    python tools/plot_bench.py --out docs/figures "docs/results/stage3_*.txt"
    python tools/plot_bench.py --bench BM_Throughput_Post --prefix post ...
    python tools/plot_bench.py --ratio BM_Throughput_Post BM_Throughput_Counter --prefix post ...
    python tools/plot_bench.py --batch --prefix post_batch "docs/results/stage16_batch_*.txt"
    python tools/plot_bench.py --steal --prefix fork_join "docs/results/stage18_steal_*.txt"
    python tools/plot_bench.py --sort --prefix sort "docs/results/stage20_sort_*.txt"
    python tools/plot_bench.py --libraries --prefix libraries "docs/results/stage21_libraries_same_*.txt"
    python tools/plot_bench.py --latency --prefix latency "docs/results/stage23_latency_none_*.txt"

--bench picks the benchmark (default BM_Throughput_Futures) and writes one
chart per metric. --ratio NUM DEN writes a single chart of NUM's throughput
divided by DEN's, per pool and invocation (hollow if either row has cv >= 5%).
--batch writes a single chart of post_batch's throughput divided by post's, by
tasks per call, from the pinned runs (text logs with _same_ or _cross_ in the name).
--steal writes a single chart of BM_ForkJoin's throughput by worker count,
ThreadPool against StealPool, from the pinned runs.
--sort writes a single chart of BM_ParallelSort's speed-up over BM_StdSort.
--libraries writes a single chart of library_bench's throughput by worker count.
--latency writes a single chart of latency_bench's percentiles with 4 workers.

Patterns are expanded by the script itself, because PowerShell does not expand
globs for native programs. Toolchain and invocation are taken from the file name
(stage3_..._gcc_inv1.txt, stage4_..._msvc_inv2.json); a file with several runs in it gets one
invocation per run.
"""

from __future__ import annotations

import argparse
import glob
import json
import re
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path

import matplotlib

matplotlib.use("Agg")  # files only, no window
import matplotlib.pyplot as plt  # noqa: E402

DEFAULT_BENCH = "BM_Throughput_Futures"
POOLS = ["ThreadPool", "CvPool", "StopCbPool", "SkipNotifyPool", "SpinPool"]
SHORT = {"ThreadPool": "TP", "CvPool": "CV", "StopCbPool": "SCB",
         "SkipNotifyPool": "Skip", "SpinPool": "Spin"}
# Categorical slots 1-5 of the dataviz reference palette, in its fixed order.
# Colour follows the pool on every chart.
COLOR = {"ThreadPool": "#257de0", "CvPool": "#f47230", "StopCbPool": "#00b894",
         "SkipNotifyPool": "#f2a600", "SpinPool": "#ee7fac"}
TOOLCHAINS = ["gcc", "clang", "msvc"]
TOOLCHAIN_LABEL = {"gcc": "GCC 14.2", "clang": "Clang 19.1", "msvc": "MSVC 19.51"}
INVOCATION_STYLE = ["-", "--", ":", "-."]
CV_LIMIT = 0.05
STEAL_COLOR = "#008a17"  # slot 6 of the same palette

# metric name -> (counter key, y-axis label, scale: "log", "share" or "ratio")
METRICS = {
    "throughput": ("items_per_second", "Tasks per second", "log"),
    "submit_share": ("submit_share", "Share of time in the submit loop", "share"),
    "notify_share": ("notify_share", "Share of submits that notified", "share"),
}
BENCH_SHORT = {"BM_Throughput_Futures": "futures", "BM_Throughput_Counter": "submit",
               "BM_Throughput_Post": "post"}

TEXT = "#191919"
TEXT_2 = "#666666"
GRID = "#e6e6e6"


@dataclass
class Point:
    mean: dict[str, float] = field(default_factory=dict)
    cv: dict[str, float] = field(default_factory=dict)


# results[toolchain][invocation][pool][workers] -> Point, for one benchmark
Results = dict[str, dict[int, dict[str, dict[int, Point]]]]

NAME_RE = re.compile(r"^(BM_\w+)<(\w+)>/(\d+)/real_time_(mean|cv)$")
Row = tuple[str, str, int, str, dict[str, float]]  # bench, pool, workers, mean|cv, counters
SUFFIX = {"": 1.0, "k": 1e3, "M": 1e6, "G": 1e9, "m": 1e-3, "u": 1e-6, "n": 1e-9}


def parse_value(text: str) -> float:
    """'2.56216M/s' -> 2562160.0, '4.11187m' -> 0.00411187, '17.18%' -> 0.1718."""
    text = text.removesuffix("/s")
    if text.endswith("%"):
        return float(text[:-1]) / 100.0
    m = re.fullmatch(r"([-+0-9.eE]+)([kMGmun]?)", text)
    if not m:
        raise ValueError(f"cannot parse counter value {text!r}")
    return float(m.group(1)) * SUFFIX[m.group(2)]


def toolchain_of(path: Path) -> str:
    name = path.name.lower()
    for tc in TOOLCHAINS:  # first of gcc, clang, msvc found in the name
        if tc in name:
            return tc
    raise ValueError(f"{path}: no toolchain (gcc, clang, msvc) in the file name")


def invocation_of(path: Path) -> int:
    m = re.search(r"inv(\d+)", path.name)
    return int(m.group(1)) if m else 1


def runs_from_text(path: Path) -> list[list[Row]]:
    """Each 'Running ...' header starts a new run; returns rows per run."""
    runs: list[list] = []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("Running "):
            runs.append([])
            continue
        parts = line.split()
        if not parts or not runs:
            continue
        m = NAME_RE.match(parts[0])
        if not m:
            continue
        counters = {}
        for token in parts[1:]:
            if "=" in token:
                key, value = token.split("=", 1)
                if key == "pin":  # a label (same, cross), not a number
                    continue
                counters[key] = parse_value(value)
        runs[-1].append((m.group(1), m.group(2), int(m.group(3)), m.group(4), counters))
    return runs


def runs_from_json(path: Path) -> list[list[Row]]:
    data = json.loads(path.read_text(encoding="utf-8"))
    rows = []
    for b in data.get("benchmarks", []):
        m = NAME_RE.match(b.get("name", ""))
        if not m:
            continue
        counters = {k: float(v) for k, v in b.items()
                    if k in ("items_per_second", "submit_share", "notify_share")}
        rows.append((m.group(1), m.group(2), int(m.group(3)), m.group(4), counters))
    return [rows]


def load(paths: list[Path], bench: str) -> Results:
    """Rows of one benchmark from all files."""
    results: Results = defaultdict(lambda: defaultdict(lambda: defaultdict(dict)))
    for path in paths:
        tc = toolchain_of(path)
        runs = runs_from_json(path) if path.suffix == ".json" else runs_from_text(path)
        base = invocation_of(path)
        for i, rows in enumerate(r for r in runs if r):
            inv = base + i
            for name, pool, workers, kind, counters in rows:
                if name != bench:
                    continue
                point = results[tc][inv][pool].setdefault(workers, Point())
                (point.mean if kind == "mean" else point.cv).update(counters)
    return results


def ratio_results(num: Results, den: Results) -> Results:
    """num / den throughput where both have the row; cv is the worse of the two."""
    out: Results = defaultdict(lambda: defaultdict(lambda: defaultdict(dict)))
    key = "items_per_second"
    for tc, invs in num.items():
        for inv, pools in invs.items():
            for pool, pts in pools.items():
                for w, a in pts.items():
                    b = den.get(tc, {}).get(inv, {}).get(pool, {}).get(w)
                    if b is None or key not in a.mean or not b.mean.get(key):
                        continue
                    out[tc][inv][pool][w] = Point(
                        mean={"ratio": a.mean[key] / b.mean[key]},
                        cv={"ratio": max(a.cv.get(key, 0.0), b.cv.get(key, 0.0))})
    return out


def si_label(value: float, _pos=None) -> str:
    """100000 -> '100k', 2000000 -> '2M'."""
    for div, unit in ((1e6, "M"), (1e3, "k")):
        if value >= div:
            return f"{value / div:g}{unit}"
    return f"{value:g}"


def style_axes(ax, scale: str, workers: list[int]) -> None:
    ax.set_xscale("log", base=2)
    ax.set_xticks(workers, [str(w) for w in workers])
    if scale == "log":
        ax.set_yscale("log")
        ax.yaxis.set_major_locator(matplotlib.ticker.LogLocator(base=10, subs=(1.0, 2.0, 5.0)))
        ax.yaxis.set_major_formatter(matplotlib.ticker.FuncFormatter(si_label))
    ax.minorticks_off()
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color(GRID)
    ax.tick_params(colors=TEXT_2, labelsize=9, length=0)
    ax.grid(True, axis="y", color=GRID, linewidth=0.8)
    ax.set_axisbelow(True)


def plot_metric(results: Results, spec: tuple[str, str, str], out: Path) -> bool:
    key, ylabel, scale = spec
    toolchains = [tc for tc in TOOLCHAINS if tc in results]
    pools = [p for p in POOLS
             if any(key in pt.mean
                    for tc in toolchains for inv in results[tc].values()
                    for pt in inv.get(p, {}).values())]
    if not pools:
        return False

    fig, axes = plt.subplots(1, len(toolchains), figsize=(4.2 * len(toolchains), 3.6),
                             sharey=True, squeeze=False)
    max_inv = 0
    all_workers: set[int] = set()
    for ax, tc in zip(axes[0], toolchains):
        for inv in sorted(results[tc]):
            max_inv = max(max_inv, inv)
            ls = INVOCATION_STYLE[(inv - 1) % len(INVOCATION_STYLE)]
            for pool in pools:
                pts = results[tc][inv].get(pool, {})
                ws = sorted(w for w in pts if key in pts[w].mean)
                if not ws:
                    continue
                all_workers.update(ws)
                ys = [pts[w].mean[key] for w in ws]
                color = COLOR[pool]
                ax.plot(ws, ys, ls, color=color, linewidth=2, zorder=2)
                for w, y in zip(ws, ys):
                    noisy = pts[w].cv.get(key, 0.0) >= CV_LIMIT
                    ax.plot([w], [y], "o", markersize=6, zorder=3,
                            markeredgecolor="white" if not noisy else color,
                            markeredgewidth=1.5,
                            markerfacecolor="white" if noisy else color)
        ax.set_title(TOOLCHAIN_LABEL[tc], color=TEXT, fontsize=11, loc="left")
        ax.set_xlabel("Workers", color=TEXT_2, fontsize=9)
    for ax in axes[0]:
        style_axes(ax, scale, sorted(all_workers))
        if scale == "ratio":  # 1.0 = no difference
            ax.axhline(1.0, color=TEXT_2, linewidth=1, zorder=1)
    if scale == "share":
        axes[0][0].set_ylim(0, 1.05)
        axes[0][0].yaxis.set_major_formatter(
            matplotlib.ticker.PercentFormatter(xmax=1.0, decimals=0))
    elif scale == "ratio":
        values = [pt.mean[key] for tc in toolchains for inv in results[tc].values()
                  for pts in inv.values() for pt in pts.values() if key in pt.mean]
        axes[0][0].set_ylim(min(0.8, min(values) * 0.95), max(values) * 1.05)
        axes[0][0].yaxis.set_major_formatter(
            matplotlib.ticker.FuncFormatter(lambda v, _p: f"{v:g}x"))
    axes[0][0].set_ylabel(ylabel, color=TEXT_2, fontsize=9)

    handles = [plt.Line2D([], [], color=COLOR[p], linewidth=2, label=SHORT[p]) for p in pools]
    handles += [plt.Line2D([], [], color=TEXT_2, linestyle=INVOCATION_STYLE[i],
                           linewidth=2, label=f"Run {i + 1}") for i in range(max_inv)]
    handles.append(plt.Line2D([], [], linestyle="", marker="o", markersize=6,
                              markerfacecolor="white", markeredgecolor=TEXT_2,
                              markeredgewidth=1.5, label="cv ≥ 5%"))
    fig.legend(handles=handles, loc="upper center", ncol=len(handles), frameon=False,
               fontsize=9, labelcolor=TEXT, bbox_to_anchor=(0.5, 1.0),
               handlelength=2.2, columnspacing=1.2)
    fig.tight_layout(rect=(0, 0, 1, 0.9))
    fig.patch.set_facecolor("white")  # readable in GitHub dark mode too
    fmt = out.suffix.lstrip(".")
    fig.savefig(out, format=fmt, dpi=110,
                metadata={"Date": None} if fmt == "svg" else None)
    plt.close(fig)
    return True


BATCH_RE = re.compile(
    r"^BM_Throughput_Post(?:Batch/(\d+)/(\d+)|<ThreadPool>/(\d+))/real_time_(mean|cv)$")
PLACEMENT_LABEL = {"same": "one L3 group", "cross": "across L3 groups"}
# Worker counts are ordered, so one hue from light to dark.
WORKER_COLOR = {1: "#6da7ec", 2: "#2a78d6", 4: "#0d366b"}


def load_batch(path: Path) -> dict[int, dict[int, Point]]:
    """One log: workers -> tasks per call -> Point; key 0 holds plain post."""
    rows: dict[int, dict[int, Point]] = defaultdict(lambda: defaultdict(Point))
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = line.split()
        m = BATCH_RE.match(parts[0]) if parts else None
        if not m:
            continue
        point = rows[int(m.group(1) or m.group(3))][int(m.group(2) or 0)]
        for token in parts[1:]:
            if token.startswith("items_per_second="):
                value = parse_value(token.split("=", 1)[1])
                (point.mean if m.group(4) == "mean" else point.cv)["rate"] = value
    return rows


def plot_batch(paths: list[Path], out: Path) -> bool:
    """post_batch / post by tasks per call; one line per invocation."""
    panels: dict[tuple[str, str], list] = defaultdict(list)
    for path in paths:
        placement = next((p for p in PLACEMENT_LABEL if f"_{p}_" in path.name), None)
        if placement:
            panels[placement, toolchain_of(path)].append(load_batch(path))
    placements = [p for p in PLACEMENT_LABEL if any(k[0] == p for k in panels)]
    toolchains = [tc for tc in TOOLCHAINS if any(k[1] == tc for k in panels)]
    if not panels:
        return False

    fig, axes = plt.subplots(len(placements), len(toolchains), sharex=True, sharey=True,
                             figsize=(4.2 * len(toolchains), 3.2 * len(placements) + 0.5),
                             squeeze=False)
    for row, placement in zip(axes, placements):
        for ax, tc in zip(row, toolchains):
            for run in panels[placement, tc]:
                for workers, color in WORKER_COLOR.items():
                    base = run[workers][0]
                    sizes = sorted(s for s in run[workers] if s > 0)
                    ys = [run[workers][s].mean["rate"] / base.mean["rate"] for s in sizes]
                    ax.plot(sizes, ys, "-", color=color, linewidth=1.2, zorder=2)
                    for s, y in zip(sizes, ys):
                        noisy = max(run[workers][s].cv["rate"], base.cv["rate"]) >= CV_LIMIT
                        ax.plot([s], [y], "o", markersize=5, zorder=3, markeredgewidth=1.2,
                                markeredgecolor=color if noisy else "white",
                                markerfacecolor="white" if noisy else color)
            ax.set_title(f"{TOOLCHAIN_LABEL[tc]}, {PLACEMENT_LABEL[placement]}",
                         color=TEXT, fontsize=11, loc="left")
            style_axes(ax, "log", [1])
            ax.set_xscale("log", base=10)
            ax.set_xticks([1, 10, 100, 1000, 10000], ["1", "10", "100", "1,000", "10,000"])
            ax.yaxis.set_major_formatter(
                matplotlib.ticker.FuncFormatter(lambda v, _p: f"{v:g}x"))
            ax.minorticks_off()
            ax.axhline(1.0, color=TEXT_2, linewidth=1, zorder=1)
        row[0].set_ylabel("post_batch ÷ post throughput", color=TEXT_2, fontsize=9)
    for ax in axes[-1]:
        ax.set_xlabel("Tasks per call", color=TEXT_2, fontsize=9)

    handles = [plt.Line2D([], [], color=c, linewidth=2,
                          label=f"{w} worker{'s' if w > 1 else ''}")
               for w, c in WORKER_COLOR.items()]
    handles.append(plt.Line2D([], [], linestyle="", marker="o", markersize=6,
                              markerfacecolor="white", markeredgecolor=TEXT_2,
                              markeredgewidth=1.5, label="cv ≥ 5%"))
    fig.legend(handles=handles, loc="upper center", ncol=len(handles), frameon=False,
               fontsize=9, labelcolor=TEXT, bbox_to_anchor=(0.5, 1.0))
    fig.tight_layout(rect=(0, 0, 1, 0.95))
    fig.patch.set_facecolor("white")
    fmt = out.suffix.lstrip(".")
    fig.savefig(out, format=fmt, dpi=110,
                metadata={"Date": None} if fmt == "svg" else None)
    plt.close(fig)
    return True


def plot_steal(paths: list[Path], out: Path) -> bool:
    """BM_ForkJoin throughput by workers; one line per pool and invocation."""
    pools = {"ThreadPool": COLOR["ThreadPool"], "StealPool": STEAL_COLOR}
    results = {p: load([f for f in paths if f"_{p}_" in f.name], "BM_ForkJoin")
               for p in PLACEMENT_LABEL}
    results = {p: r for p, r in results.items() if r}
    if not results:
        return False
    toolchains = [tc for tc in TOOLCHAINS if any(tc in r for r in results.values())]
    workers = [1, 2, 4]
    fig, axes = plt.subplots(len(results), len(toolchains), sharex=True, sharey=True,
                             figsize=(4.2 * len(toolchains), 3.2 * len(results) + 0.5),
                             squeeze=False)
    for row, (placement, result) in zip(axes, results.items()):
        for ax, tc in zip(row, toolchains):
            for run in result[tc].values():
                for pool, color in pools.items():
                    points = [run[pool][w] for w in workers]
                    ys = [p.mean["items_per_second"] for p in points]
                    ax.plot(workers, ys, "-", color=color, linewidth=1.2, zorder=2)
                    for w, y, p in zip(workers, ys, points):
                        noisy = p.cv["items_per_second"] >= CV_LIMIT
                        ax.plot([w], [y], "o", markersize=5, zorder=3, markeredgewidth=1.2,
                                markeredgecolor=color if noisy else "white",
                                markerfacecolor="white" if noisy else color)
            ax.set_title(f"{TOOLCHAIN_LABEL[tc]}, {PLACEMENT_LABEL[placement]}",
                         color=TEXT, fontsize=11, loc="left")
            style_axes(ax, "log", workers)
        row[0].set_ylabel("Tasks per second", color=TEXT_2, fontsize=9)
    for ax in axes[-1]:
        ax.set_xlabel("Workers", color=TEXT_2, fontsize=9)
    handles = [plt.Line2D([], [], color=c, linewidth=2, label=p) for p, c in pools.items()]
    handles.append(plt.Line2D([], [], linestyle="", marker="o", markersize=6,
                              markerfacecolor="white", markeredgecolor=TEXT_2,
                              markeredgewidth=1.5, label="cv ≥ 5%"))
    fig.legend(handles=handles, loc="upper center", ncol=len(handles), frameon=False,
               fontsize=9, labelcolor=TEXT, bbox_to_anchor=(0.5, 1.0))
    fig.tight_layout(rect=(0, 0, 1, 0.95))
    fig.patch.set_facecolor("white")
    fmt = out.suffix.lstrip(".")
    fig.savefig(out, format=fmt, dpi=110,
                metadata={"Date": None} if fmt == "svg" else None)
    plt.close(fig)
    return True


SORT_RE = re.compile(r"^BM_(StdSort|ParallelSort)/(\d+)(?:/(\d+))?/real_time_(mean|cv)\s+([\d.]+)")
SORT_COLOR = {1 << 16: "#6da7ec", 1 << 20: "#2a78d6", 1 << 24: "#0d366b"}  # small to large


def plot_sort(paths: list[Path], out: Path) -> bool:
    """Speed-up of the parallel sort by workers; one line per size and invocation."""
    runs: dict[str, list[dict]] = defaultdict(list)
    for path in paths:
        rows: dict = defaultdict(dict)  # (elements, workers; 0 = std::sort) -> mean, cv
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            if m := SORT_RE.match(line):
                rows[int(m.group(2)), int(m.group(3) or 0)][m.group(4)] = float(m.group(5))
        if rows:
            runs[toolchain_of(path)].append(rows)
    if not runs:
        return False
    toolchains = [tc for tc in TOOLCHAINS if tc in runs]
    fig, axes = plt.subplots(1, len(toolchains), sharey=True, squeeze=False,
                             figsize=(4.2 * len(toolchains), 3.9))
    for ax, tc in zip(axes[0], toolchains):
        for rows in runs[tc]:
            for size, color in SORT_COLOR.items():
                base = rows[size, 0]
                workers = sorted(w for n, w in rows if n == size and w > 0)
                ys = [base["mean"] / rows[size, w]["mean"] for w in workers]
                ax.plot(workers, ys, "-", color=color, linewidth=1.2, zorder=2)
                for w, y in zip(workers, ys):
                    noisy = max(base["cv"], rows[size, w]["cv"]) >= 100 * CV_LIMIT
                    ax.plot([w], [y], "o", markersize=5, zorder=3, markeredgewidth=1.2,
                            markeredgecolor=color if noisy else "white",
                            markerfacecolor="white" if noisy else color)
        ax.set_title(TOOLCHAIN_LABEL[tc], color=TEXT, fontsize=11, loc="left")
        style_axes(ax, "log", workers)
        ax.set_yticks([1, 2, 4, 8])
        ax.yaxis.set_major_formatter(matplotlib.ticker.FuncFormatter(lambda v, _p: f"{v:g}x"))
        ax.minorticks_off()
        ax.axhline(1.0, color=TEXT_2, linewidth=1, zorder=1)
        ax.set_xlabel("Workers", color=TEXT_2, fontsize=9)
    axes[0][0].set_ylabel("Speed-up over std::sort", color=TEXT_2, fontsize=9)
    handles = [plt.Line2D([], [], color=c, linewidth=2, label=f"{n:,} elements")
               for n, c in SORT_COLOR.items()]
    handles.append(plt.Line2D([], [], linestyle="", marker="o", markersize=6,
                              markerfacecolor="white", markeredgecolor=TEXT_2,
                              markeredgewidth=1.5, label="cv ≥ 5%"))
    fig.legend(handles=handles, loc="upper center", ncol=len(handles), frameon=False,
               fontsize=9, labelcolor=TEXT, bbox_to_anchor=(0.5, 1.0))
    fig.tight_layout(rect=(0, 0, 1, 0.93))
    fig.patch.set_facecolor("white")
    fmt = out.suffix.lstrip(".")
    fig.savefig(out, format=fmt, dpi=110,
                metadata={"Date": None} if fmt == "svg" else None)
    plt.close(fig)
    return True


LIBRARIES = {"Ours": ("ThreadPool", COLOR["ThreadPool"], "-"),
             "OursStealing": ("WorkStealingPool", STEAL_COLOR, "-"),
             "OursGroup": ("TaskGroup", "#14532d", "-"),
             "Bs": ("BS::thread_pool", "#f47230", "-"),
             "Asio": ("Asio", "#ee7fac", "-"),
             "AsioDefer": ("Asio, defer", "#ee7fac", "--"),
             "Taskflow": ("Taskflow", "#f2a600", "-"),
             "Tbb": ("oneTBB", "#6a4ce2", "-"),
             "TbbMainHelps": ("oneTBB, main helps", "#6a4ce2", "--")}
LIBRARY_BENCH = {"BM_Outside": "tasks from outside", "BM_TreePost": "tree, nobody waits",
                 "BM_TreeWait": "tree, tasks wait"}


def plot_libraries(paths: list[Path], out: Path) -> bool:
    """library_bench throughput by workers; one line per library and invocation."""
    results = {b: r for b in LIBRARY_BENCH if (r := load(paths, b))}
    if not results:
        return False
    workers = [1, 2, 4]
    fig, axes = plt.subplots(len(results), len(TOOLCHAINS), sharex=True, sharey="row",
                             figsize=(4.2 * len(TOOLCHAINS), 0.4 + 3 * len(results)), squeeze=False)
    shown = {lib for r in results.values() for tc in r.values() for run in tc.values() for lib in run}
    for row, (bench, result) in zip(axes, results.items()):
        for ax, tc in zip(row, TOOLCHAINS):
            for run in result[tc].values():
                for lib, (_label, color, style) in LIBRARIES.items():
                    if lib not in run:
                        continue
                    points = [run[lib][w] for w in workers]
                    ys = [p.mean["items_per_second"] for p in points]
                    ax.plot(workers, ys, style, color=color, linewidth=1.2, zorder=2)
                    for w, y, p in zip(workers, ys, points):
                        noisy = p.cv["items_per_second"] >= CV_LIMIT
                        ax.plot([w], [y], "o", markersize=5, zorder=3, markeredgewidth=1.2,
                                markeredgecolor=color if noisy else "white",
                                markerfacecolor="white" if noisy else color)
            ax.set_title(f"{TOOLCHAIN_LABEL[tc]}, {LIBRARY_BENCH[bench]}",
                         color=TEXT, fontsize=11, loc="left")
            style_axes(ax, "log", workers)
        row[0].set_ylabel("Tasks per second", color=TEXT_2, fontsize=9)
    for ax in axes[-1]:
        ax.set_xlabel("Workers", color=TEXT_2, fontsize=9)
    handles = [plt.Line2D([], [], color=c, linewidth=2, linestyle=s, label=n)
               for lib, (n, c, s) in LIBRARIES.items() if lib in shown]
    handles.append(plt.Line2D([], [], linestyle="", marker="o", markersize=6,
                              markerfacecolor="white", markeredgecolor=TEXT_2,
                              markeredgewidth=1.5, label="cv ≥ 5%"))
    fig.legend(handles=handles, loc="upper center", ncol=len(handles), frameon=False,
               fontsize=9, labelcolor=TEXT, bbox_to_anchor=(0.5, 1.0))
    fig.tight_layout(rect=(0, 0, 1, 1 - 0.329 / fig.get_figheight()))
    fig.patch.set_facecolor("white")
    fmt = out.suffix.lstrip(".")
    fig.savefig(out, format=fmt, dpi=110,
                metadata={"Date": None} if fmt == "svg" else None)
    plt.close(fig)
    return True


LATENCY_RE = re.compile(r"^(\S+)\s+(busy|pause|load \d+%)\s+(\d+)\s+\d+\s+[\d.]+\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s")
LATENCY_POOLS = {"(ideal)": ("ideal pool (computed)", TEXT_2, "--"),
                 "ThreadPool": ("ThreadPool", COLOR["ThreadPool"], "-"),
                 "WorkStealingPool": ("WorkStealingPool", STEAL_COLOR, "-"),
                 "SpinPool": ("SpinPool", COLOR["SpinPool"], "-")}
LATENCY_MODES = {"busy": "round trip, no pause", "load 50%": "start delay, 50% load"}


def plot_latency(paths: list[Path], out: Path) -> bool:
    """latency_bench percentiles with 4 workers; one line per pool and invocation."""
    runs: dict[str, list[dict]] = defaultdict(list)
    for path in paths:
        rows = {(m.group(1), m.group(2)): [float(m.group(i)) for i in (4, 5, 6)]
                for line in path.read_text(encoding="utf-8", errors="replace").splitlines()
                if (m := LATENCY_RE.match(line)) and m.group(3) == "4"}
        if rows:
            runs[toolchain_of(path)].append(rows)
    if not runs:
        return False
    toolchains = [tc for tc in TOOLCHAINS if tc in runs]
    fig, axes = plt.subplots(len(LATENCY_MODES), len(toolchains), sharex=True, sharey="row",
                             figsize=(4.2 * len(toolchains), 6.4), squeeze=False)
    for row, (mode, label) in zip(axes, LATENCY_MODES.items()):
        for ax, tc in zip(row, toolchains):
            for rows in runs[tc]:
                for pool, (_name, color, style) in LATENCY_POOLS.items():
                    if (pool, mode) in rows:
                        ax.plot(range(3), rows[pool, mode], style, color=color, linewidth=1.2,
                                marker="o", markersize=5, markeredgecolor="white", zorder=3)
            ax.set_title(f"{TOOLCHAIN_LABEL[tc]}, {label}", color=TEXT, fontsize=11, loc="left")
            style_axes(ax, "log", [1, 2, 4])
            ax.set_xscale("linear")
            ax.set_yscale("linear")
            ax.set_xticks(range(3), ["p50", "p99", "p99.9"])
            ax.set_xlim(-0.2, 2.2)
        row[0].set_ylim(bottom=0)  # shared by the row; after all of its data
        row[0].set_ylabel("Microseconds", color=TEXT_2, fontsize=9)
    handles = [plt.Line2D([], [], color=c, linewidth=2, linestyle=s, label=n)
               for n, c, s in LATENCY_POOLS.values()]
    fig.legend(handles=handles, loc="upper center", ncol=len(handles), frameon=False,
               fontsize=9, labelcolor=TEXT, bbox_to_anchor=(0.5, 1.0))
    fig.tight_layout(rect=(0, 0, 1, 0.95))
    fig.patch.set_facecolor("white")
    fmt = out.suffix.lstrip(".")
    fig.savefig(out, format=fmt, dpi=110,
                metadata={"Date": None} if fmt == "svg" else None)
    plt.close(fig)
    return True


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inputs", nargs="+", help="result files or glob patterns")
    ap.add_argument("--out", type=Path, default=Path("docs/figures"))
    ap.add_argument("--prefix", default="", help="file name prefix, e.g. stage4")
    ap.add_argument("--format", choices=("svg", "png"), default="svg")
    ap.add_argument("--bench", default=DEFAULT_BENCH, help="benchmark to plot")
    ap.add_argument("--ratio", nargs=2, metavar=("NUM", "DEN"),
                    help="plot NUM throughput / DEN throughput instead")
    ap.add_argument("--batch", action="store_true",
                    help="plot post_batch / post throughput by tasks per call instead")
    ap.add_argument("--libraries", action="store_true",
                    help="plot library_bench by worker count instead")
    ap.add_argument("--latency", action="store_true",
                    help="plot latency_bench percentiles with 4 workers instead")
    ap.add_argument("--sort", action="store_true",
                    help="plot the parallel sort's speed-up over std::sort instead")
    ap.add_argument("--steal", action="store_true",
                    help="plot BM_ForkJoin, ThreadPool against StealPool, instead")
    args = ap.parse_args()

    paths = sorted({Path(p) for pattern in args.inputs for p in glob.glob(pattern)})
    if not paths:
        raise SystemExit("no input files matched")
    args.out.mkdir(parents=True, exist_ok=True)
    plt.rcParams["svg.hashsalt"] = "thread-pool"  # stable ids: re-running gives the same file

    def target(metric: str) -> Path:
        name = f"{args.prefix}_{metric}" if args.prefix else metric
        return args.out / f"{name}.{args.format}"

    if args.batch:
        out = target("ratio")
        if not plot_batch(paths, out):
            raise SystemExit("no _same_ or _cross_ files matched")
        print(f"wrote {out}")
        return
    if args.libraries:
        out = target("throughput")
        if not plot_libraries(paths, out):
            raise SystemExit("no library_bench results matched")
        print(f"wrote {out}")
        return
    if args.latency:
        out = target("percentiles")
        if not plot_latency(paths, out):
            raise SystemExit("no latency_bench results matched")
        print(f"wrote {out}")
        return
    if args.sort:
        out = target("speedup")
        if not plot_sort(paths, out):
            raise SystemExit("no sort_bench results matched")
        print(f"wrote {out}")
        return
    if args.steal:
        out = target("throughput")
        if not plot_steal(paths, out):
            raise SystemExit("no _same_ or _cross_ files matched")
        print(f"wrote {out}")
        return
    if args.ratio:
        num, den = args.ratio
        results = ratio_results(load(paths, num), load(paths, den))
        label = (f"{BENCH_SHORT.get(num, num)} ÷ {BENCH_SHORT.get(den, den)} "
                 "throughput")
        jobs = [(results, ("ratio", label, "ratio"), target("ratio"))]
    else:
        results = load(paths, args.bench)
        jobs = [(results, METRICS[m], target(m)) for m in METRICS]
    for res, spec, out in jobs:
        if plot_metric(res, spec, out):
            print(f"wrote {out}")


if __name__ == "__main__":
    main()
