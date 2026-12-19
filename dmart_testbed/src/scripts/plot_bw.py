#!/usr/bin/env python3
"""
plot_bw.py  –  Plot per-flow bandwidth vs. time from flow_gen's --bwlog CSV.

CSV format written by flow_gen (streaming, updated live during experiment):
    ts_us, flow_id, flowid, bytes, interval_us, win

All sockets for the same flow (data + probe) share the same flow_id and
flowid, so their samples are aggregated into one bandwidth curve per flow
by binning on time and summing bytes within each bin.

The x-axis is flow-relative time (seconds from the start of each flow),
so flows of different sizes can be overlaid and compared directly.

Usage
-----
    # One file – interactive window
    python3 plot_bw.py bw_market.csv

    # Two files overlaid on the same figure (e.g. market vs baseline)
    python3 plot_bw.py bw_market.csv bw_baseline.csv

    # Live auto-refresh (useful while experiment is still running)
    python3 plot_bw.py bw_market.csv --live

    # Save instead of showing
    python3 plot_bw.py bw_market.csv bw_baseline.csv --out compare.png

Options
-------
    --live              Refresh every --refresh-ms milliseconds (default 1000).
    --refresh-ms N      Refresh interval for live mode (default 1000 ms).
    --unit {gbps|mbps}  Y-axis unit (default: gbps).
    --smooth N          Rolling-average window in bins (default 3).
    --bin-us N          Bin width for aggregating parallel sockets (default 10000).
    --no-win            Omit WIN/LOSE shading.
    --no-agg            Omit the aggregate bandwidth subplot.
    --max-flows N       Show only first N flows per file (default: all).
    --out FILE          Save to FILE and exit (disables live and interactive modes).
"""

import argparse
import sys
from pathlib import Path

import numpy as np
import pandas as pd
import matplotlib
import matplotlib.pyplot as plt
import matplotlib.cm as cm
import matplotlib.colors as mcolors

# ── helpers ───────────────────────────────────────────────────────────────────

WIN_COLOR  = "#44bb4422"   # transparent green  – WIN shading
LOSE_COLOR = "#bb444422"   # transparent red    – LOSE shading

# Line styles per input file so two files stay visually distinct
FILE_LINESTYLES = ["-", "--"]


def flow_colormap(n: int):
    """
    Return a callable color(i) → RGBA for i in 0..n-1.
    ≤10 flows: use the qualitative tab10 palette (distinct hues).
    ≤20 flows: use tab20.
    >20 flows:  use the viridis continuous colormap so every flow gets
                a unique shade; a colorbar is added to the axis.
    """
    if n <= 10:
        colors = plt.cm.tab10.colors
        return lambda i: colors[i % len(colors)], False
    if n <= 20:
        colors = plt.cm.tab20.colors
        return lambda i: colors[i % len(colors)], False
    cmap = cm.get_cmap("viridis", n)
    return lambda i: cmap(i / max(n - 1, 1)), True   # True → add colorbar


# ── CSV loading & aggregation ──────────────────────────────────────────────────

def load_csv(path: str) -> pd.DataFrame:
    """Read CSV; return empty DataFrame if file doesn't exist or has no data yet."""
    p = Path(path)
    if not p.exists():
        print(f"  WARNING: {path} — file not found", file=sys.stderr)
        return pd.DataFrame()
    try:
        df = pd.read_csv(path, comment="#")
    except Exception as e:
        print(f"  WARNING: {path} — parse error: {e}", file=sys.stderr)
        return pd.DataFrame()
    required = {"ts_us", "flow_id", "flowid", "bytes", "interval_us", "win"}
    if not required.issubset(df.columns):
        missing = required - set(df.columns)
        sys.exit(f"ERROR: {path} missing columns {missing}")
    n_rows = len(df)
    n_flows = df["flow_id"].nunique() if n_rows else 0
    print(f"  {path}: {n_rows} rows, {n_flows} unique flow(s)", file=sys.stderr)
    if n_rows == 0:
        print(f"  WARNING: {path} has no data rows yet — "
              f"has flow_gen finished at least one bw interval?",
              file=sys.stderr)
    return df


def aggregate_flow(gdf: pd.DataFrame, bin_us: float, unit: str) -> pd.DataFrame:
    """
    Given all rows for one logical flow (possibly multiple parallel sockets),
    distribute every interval sample over the bins it overlaps.  A row describes
    bytes transferred over [ts_us - interval_us, ts_us], not an instantaneous
    transfer at ts_us.  Assigning the whole row to its ending bin can turn eight
    12.5-MB final samples into a fictitious 800-Gbps one-millisecond spike.

    Return tidy DataFrame:
        t_s, bw, win
    """
    bins = {}
    for row in gdf.itertuples(index=False):
        end = max(float(row.ts_us), 0.0)
        duration = max(float(row.interval_us), 1.0)
        start = max(end - duration, 0.0)
        effective_duration = max(end - start, 1.0)

        first_bin = int(start // bin_us)
        # Treat the interval as half-open [start, end), so a sample ending
        # exactly on a bin boundary is not counted in the following bin.
        last_bin = int(max(start, end - 1e-9) // bin_us)
        for bin_idx in range(first_bin, last_bin + 1):
            bin_start = bin_idx * bin_us
            bin_end = bin_start + bin_us
            overlap = max(0.0, min(end, bin_end) - max(start, bin_start))
            if overlap <= 0:
                continue
            weight = overlap / effective_duration
            entry = bins.setdefault(bin_idx, [0.0, 0.0, 0.0])
            entry[0] += float(row.bytes) * weight
            entry[1] += float(row.win) * overlap
            entry[2] += overlap

    agg = pd.DataFrame([
        {
            "bin": bin_idx,
            "bytes_sum": values[0],
            "win_mean": values[1] / values[2] if values[2] else 0.0,
        }
        for bin_idx, values in sorted(bins.items())
    ])
    if agg.empty:
        return pd.DataFrame(columns=["t_s", "bw", "win"])

    agg["t_s"]    = agg["bin"] * bin_us / 1e6
    # bytes / bin_us  →  bytes/µs = MB/s  →  ×8 → Mbps  →  /1000 → Gbps
    agg["bw_gbps"] = agg["bytes_sum"] * 8.0 / bin_us / 1_000
    agg["bw"]      = agg["bw_gbps"] * (1_000 if unit == "mbps" else 1.0)
    agg["win"]     = (agg["win_mean"] > 0.5).astype(int)
    return agg.sort_values("t_s").reset_index(drop=True)


def smooth(series: pd.Series, window: int) -> np.ndarray:
    if window <= 1:
        return series.values
    return series.rolling(window, min_periods=1, center=True).mean().values


# ── Drawing ───────────────────────────────────────────────────────────────────

def draw(ax_flow, ax_agg, datasets, args):
    """
    datasets : list of (label, DataFrame)
    ax_flow  : Axes for per-flow curves
    ax_agg   : Axes for aggregate total (or None)
    """
    unit_label = "Gbps" if args.unit == "gbps" else "Mbps"
    bin_us     = args.bin_us

    ax_flow.clear()
    if ax_agg is not None:
        ax_agg.clear()

    # Collect all unique flow_ids across all files to assign consistent colors.
    all_fids = sorted(set(
        int(fid)
        for _, df in datasets if not df.empty
        for fid in df["flow_id"].unique()
    ))
    if args.max_flows:
        all_fids = all_fids[:args.max_flows]

    n_flows  = len(all_fids)
    color_fn, use_colorbar = flow_colormap(n_flows)
    fid_color = {fid: color_fn(i) for i, fid in enumerate(all_fids)}

    legend_handles = []
    legend_labels  = []
    agg_plotted    = False   # track whether ax_agg has any artists

    for file_idx, (label, df) in enumerate(datasets):
        if df.empty:
            continue

        ls      = FILE_LINESTYLES[file_idx % len(FILE_LINESTYLES)]
        agg_t   = None
        agg_bw  = None

        # Group by flow_id; also group by flowid to merge parallel sockets.
        flow_groups = df.groupby("flow_id", sort=True)
        for fid, gdf in flow_groups:
            if int(fid) not in fid_color:
                continue   # filtered by --max-flows

            # Merge all socket sub-streams (same flow_id) via binning.
            fa = aggregate_flow(gdf, bin_us, args.unit)
            if fa.empty:
                continue

            color  = fid_color[int(fid)]
            bw_s   = smooth(fa["bw"], args.smooth)
            t      = fa["t_s"].values

            # Label: include file stem only when more than one file is given.
            lbl = f"flow {fid}" if len(datasets) == 1 else f"{label} · flow {fid}"
            line, = ax_flow.plot(t, bw_s,
                                  color=color, linestyle=ls,
                                  linewidth=1.2, alpha=0.85,
                                  label=lbl)
            legend_handles.append(line)
            legend_labels.append(lbl)

            # WIN/LOSE shading (probe-mode only; skip when all same).
            if not args.no_win and fa["win"].nunique() > 1:
                win_arr = fa["win"].values
                prev = None
                seg_start = t[0]
                for i, w in enumerate(win_arr):
                    if w != prev:
                        if prev is not None:
                            ax_flow.axvspan(seg_start, t[i],
                                            color=WIN_COLOR if prev else LOSE_COLOR,
                                            linewidth=0)
                        seg_start = t[i]
                        prev = w
                ax_flow.axvspan(seg_start, t[-1],
                                color=WIN_COLOR if prev else LOSE_COLOR,
                                linewidth=0)

            # Accumulate aggregate for this file
            if ax_agg is not None:
                if agg_t is None:
                    agg_t  = t.copy()
                    agg_bw = bw_s.copy()
                else:
                    t_max  = max(agg_t[-1], t[-1])
                    grid   = np.linspace(0, t_max,
                                         max(len(agg_t), len(t), 300))
                    agg_bw = (np.interp(grid, agg_t, agg_bw, left=0, right=0) +
                              np.interp(grid, t,     bw_s,   left=0, right=0))
                    agg_t  = grid

        if ax_agg is not None and agg_t is not None:
            agg_color = "steelblue" if file_idx == 0 else "darkorange"
            ax_agg.fill_between(agg_t, agg_bw, alpha=0.20, color=agg_color)
            ax_agg.plot(agg_t, agg_bw,
                        label=f"{label} total",
                        color=agg_color, linestyle=ls, linewidth=1.5)
            agg_plotted = True

    # ── Per-flow axis formatting ──────────────────────────────────────────────
    ax_flow.set_ylabel(f"Throughput ({unit_label})")
    ax_flow.set_xlabel("Time (s)")
    ax_flow.set_title("Per-flow bandwidth  (threads aggregated per flow_id)")
    ax_flow.set_ylim(bottom=0)

    if not legend_handles:
        ax_flow.text(0.5, 0.5, "No data\n(CSV files are empty or have no rows yet)",
                     ha="center", va="center", transform=ax_flow.transAxes,
                     fontsize=12, color="gray")

    if legend_handles:
        if use_colorbar:
            # Too many flows for a text legend – draw a colorbar instead.
            sm = plt.cm.ScalarMappable(
                cmap="viridis",
                norm=mcolors.Normalize(vmin=min(all_fids), vmax=max(all_fids)),
            )
            sm.set_array([])
            cbar = ax_flow.get_figure().colorbar(sm, ax=ax_flow, pad=0.01)
            cbar.set_label("flow_id", fontsize=9)
        else:
            # Qualitative colors: show a compact legend.
            ncol = max(1, n_flows // 10)   # wrap into columns if many entries
            ax_flow.legend(legend_handles, legend_labels,
                           fontsize=7, loc="upper right",
                           ncol=ncol, framealpha=0.7,
                           handlelength=1.5, columnspacing=0.8)

    # ── Aggregate axis formatting ─────────────────────────────────────────────
    if ax_agg is not None:
        ax_agg.set_ylabel(f"Aggregate ({unit_label})")
        ax_agg.set_xlabel("Time (s)")
        ax_agg.set_title("Sum of all flows")
        ax_agg.set_ylim(bottom=0)
        if agg_plotted:
            ax_agg.legend(fontsize=9, loc="upper right")


# ── Main ──────────────────────────────────────────────────────────────────────

def parse_args():
    p = argparse.ArgumentParser(
        description="Plot per-flow bandwidth from flow_gen --bwlog CSV(s).",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    p.add_argument("csvfiles", nargs="+", metavar="CSV",
                   help="One or two bwlog CSV files.")
    p.add_argument("--live", action="store_true",
                   help="Auto-refresh while experiment is running.")
    p.add_argument("--refresh-ms", type=int, default=1000, metavar="N",
                   help="Refresh interval in live mode (ms, default 1000).")
    p.add_argument("--unit", choices=["gbps", "mbps"], default="gbps",
                   help="Y-axis unit (default: gbps).")
    p.add_argument("--smooth", type=int, default=3, metavar="N",
                   help="Rolling-average window in bins (default 3).")
    p.add_argument("--bin-us", type=float, default=1_000.0, metavar="N",
                   help="Aggregation bin width in µs (default 1000 = 1 ms).")
    p.add_argument("--no-win", action="store_true",
                   help="Omit WIN/LOSE shading.")
    p.add_argument("--no-agg", action="store_true",
                   help="Omit aggregate bandwidth subplot.")
    p.add_argument("--max-flows", type=int, default=None, metavar="N",
                   help="Show only the first N flows (default: all).")
    p.add_argument("--out", metavar="FILE", default=None,
                   help="Save to FILE and exit (png/pdf/svg).")
    return p.parse_args()


def main():
    args = parse_args()

    if len(args.csvfiles) > 2:
        print("WARNING: more than 2 CSV files given; only the first two will be plotted.")
        args.csvfiles = args.csvfiles[:2]

    file_labels = [Path(f).stem for f in args.csvfiles]

    if args.out:
        matplotlib.use("Agg")
        args.live = False

    matplotlib.rcParams.update({
        "figure.dpi": 150,
        "font.size": 10,
        "axes.grid": True,
        "grid.alpha": 0.35,
    })

    n_rows = 2 if not args.no_agg else 1
    fig, axes_arr = plt.subplots(n_rows, 1,
                                  figsize=(11, 4 * n_rows),
                                  squeeze=False)
    ax_flow = axes_arr[0][0]
    ax_agg  = axes_arr[1][0] if not args.no_agg else None

    def refresh(_frame=None):
        datasets = [
            (lbl, load_csv(path))
            for lbl, path in zip(file_labels, args.csvfiles)
        ]
        draw(ax_flow, ax_agg, datasets, args)
        fig.canvas.draw_idle()

    if args.live:
        from matplotlib.animation import FuncAnimation
        ani = FuncAnimation(fig, refresh,
                            interval=args.refresh_ms,
                            cache_frame_data=False)
        fig._ani = ani   # prevent GC

    refresh()

    fig.suptitle("Bandwidth over time  –  flow_gen bwlog", fontsize=12, y=1.01)
    fig.tight_layout()

    if args.out:
        fig.savefig(args.out, bbox_inches="tight")
        print(f"Saved → {args.out}")
    else:
        if args.live:
            print(f"Live mode: refreshing every {args.refresh_ms} ms  "
                  f"(Ctrl-C or close window to stop)")
        plt.show()


if __name__ == "__main__":
    main()
