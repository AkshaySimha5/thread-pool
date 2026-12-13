"""Plot Google Benchmark results for BM_Throughput_Futures.

Reads raw results (console text logs saved with --benchmark_report_aggregates_only,
or JSON written with --benchmark_out=<file> --benchmark_out_format=json) and
writes one SVG per metric. Every invocation is drawn as its own line, never
averaged with the others, so run-to-run spread stays visible. Points whose
coefficient of variation is >= 5% are drawn hollow (the README's ⚠ rule).

Usage (from the repo root, with the venv active):
    python tools/plot_bench.py --out docs/figures "docs/results/stage3_*.txt"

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

BENCH = "BM_Throughput_Futures"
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

METRICS = {
    "throughput": ("items_per_second", "Tasks per second", True),
    "submit_share": ("submit_share", "Share of time in the submit loop", False),
    "notify_share": ("notify_share", "Share of submits that notified", False),
}

TEXT = "#191919"
TEXT_2 = "#666666"
GRID = "#e6e6e6"


@dataclass
class Point:
    mean: dict[str, float] = field(default_factory=dict)
    cv: dict[str, float] = field(default_factory=dict)


# results[toolchain][invocation][pool][workers] -> Point
Results = dict[str, dict[int, dict[str, dict[int, Point]]]]

NAME_RE = re.compile(rf"^{BENCH}<(\w+)>/(\d+)/real_time_(mean|cv)$")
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
    for tc in TOOLCHAINS:  # clang before gcc: 'clangpp' contains 'gpp'
        if tc in name:
            return tc
    raise ValueError(f"{path}: no toolchain (gcc, clang, msvc) in the file name")


def invocation_of(path: Path) -> int:
    m = re.search(r"inv(\d+)", path.name)
    return int(m.group(1)) if m else 1


def runs_from_text(path: Path) -> list[list[tuple[str, int, str, dict[str, float]]]]:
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
                counters[key] = parse_value(value)
        runs[-1].append((m.group(1), int(m.group(2)), m.group(3), counters))
    return runs


def runs_from_json(path: Path) -> list[list[tuple[str, int, str, dict[str, float]]]]:
    data = json.loads(path.read_text(encoding="utf-8"))
    rows = []
    for b in data.get("benchmarks", []):
        m = NAME_RE.match(b.get("name", ""))
        if not m:
            continue
        counters = {k: float(v) for k, v in b.items()
                    if k in ("items_per_second", "submit_share", "notify_share")}
        rows.append((m.group(1), int(m.group(2)), m.group(3), counters))
    return [rows]


def load(paths: list[Path]) -> Results:
    results: Results = defaultdict(lambda: defaultdict(lambda: defaultdict(dict)))
    for path in paths:
        tc = toolchain_of(path)
        runs = runs_from_json(path) if path.suffix == ".json" else runs_from_text(path)
        base = invocation_of(path)
        for i, rows in enumerate(r for r in runs if r):
            inv = base + i
            for pool, workers, kind, counters in rows:
                point = results[tc][inv][pool].setdefault(workers, Point())
                (point.mean if kind == "mean" else point.cv).update(counters)
    return results


def si_label(value: float, _pos=None) -> str:
    """100000 -> '100k', 2000000 -> '2M'."""
    for div, unit in ((1e6, "M"), (1e3, "k")):
        if value >= div:
            return f"{value / div:g}{unit}"
    return f"{value:g}"


def style_axes(ax, log_y: bool, workers: list[int]) -> None:
    ax.set_xscale("log", base=2)
    ax.set_xticks(workers, [str(w) for w in workers])
    if log_y:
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


def plot_metric(results: Results, metric: str, out: Path) -> bool:
    key, ylabel, log_y = METRICS[metric]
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
        style_axes(ax, log_y, sorted(all_workers))
    if not log_y:
        axes[0][0].set_ylim(0, 1.05)
        axes[0][0].yaxis.set_major_formatter(
            matplotlib.ticker.PercentFormatter(xmax=1.0, decimals=0))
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


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inputs", nargs="+", help="result files or glob patterns")
    ap.add_argument("--out", type=Path, default=Path("docs/figures"))
    ap.add_argument("--prefix", default="", help="file name prefix, e.g. stage4")
    ap.add_argument("--format", choices=("svg", "png"), default="svg")
    args = ap.parse_args()

    paths = sorted({Path(p) for pattern in args.inputs for p in glob.glob(pattern)})
    if not paths:
        raise SystemExit("no input files matched")
    results = load(paths)
    args.out.mkdir(parents=True, exist_ok=True)
    plt.rcParams["svg.hashsalt"] = "thread-pool"  # stable ids: re-running gives the same file
    for metric in METRICS:
        name = f"{args.prefix}_{metric}" if args.prefix else metric
        name += f".{args.format}"
        if plot_metric(results, metric, args.out / name):
            print(f"wrote {args.out / name}")


if __name__ == "__main__":
    main()
