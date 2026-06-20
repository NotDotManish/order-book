"""Static charts for the backtest experiments (M5.6), written as PNG files.

Style: light chart surface, recessive grid and axes, 2 px lines with 8 px
markers, categorical colours in a fixed order (validated for colour-vision
deficiency), a legend plus direct labels at the line ends, one y-axis per
chart (two measures -> two stacked panels, never a second axis). The data
behind every chart is written next to it as CSV.
"""

from __future__ import annotations

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

SURFACE = "#fcfcfb"
INK = "#0b0b0b"
INK_2 = "#52514e"
MUTED = "#898781"
GRID = "#e1e0d9"
AXIS = "#c3c2b7"
SERIES = ["#2a78d6", "#eb6834", "#1baf7a", "#eda100"]  # categorical slots 1-4, fixed order
MARKERS = ["o", "s", "^", "D"]  # secondary encoding alongside colour

plt.rcParams.update({
    "font.family": "sans-serif",
    "font.sans-serif": ["Helvetica Neue", "Helvetica", "Arial", "DejaVu Sans"],
    "font.size": 10,
    "figure.facecolor": SURFACE,
    "axes.facecolor": SURFACE,
    "axes.edgecolor": AXIS,
    "axes.labelcolor": INK_2,
    "axes.titlecolor": INK,
    "axes.titlesize": 12,
    "axes.titleweight": "bold",
    "axes.titlelocation": "left",
    "axes.spines.top": False,
    "axes.spines.right": False,
    "axes.grid": True,
    "axes.axisbelow": True,
    "grid.color": GRID,
    "grid.linewidth": 0.8,
    "xtick.color": MUTED,
    "ytick.color": MUTED,
    "xtick.labelcolor": INK_2,
    "ytick.labelcolor": INK_2,
    "legend.frameon": False,
    "legend.labelcolor": INK_2,
    "savefig.facecolor": SURFACE,
    "savefig.dpi": 150,
})


def _line(ax, x, y, i, label):
    ax.plot(x, y, color=SERIES[i], linewidth=2, marker=MARKERS[i], markersize=8,
            markeredgecolor=SURFACE, markeredgewidth=2, label=label, zorder=3)


def _end_labels(ax, xs, ys, labels, side="right"):
    """Direct labels beside one end of each line, nudged apart vertically so
    they never overlap (positions computed in data units, then offset)."""
    order = np.argsort(ys)
    ymin, ymax = ax.get_ylim()
    gap = (ymax - ymin) * 0.055
    placed = []
    for k in order:
        y = ys[k]
        if placed and y - placed[-1] < gap:
            y = placed[-1] + gap
        placed.append(y)
        ax.annotate(labels[k], (xs[k], y), xytext=(10 if side == "right" else -12, 0), textcoords="offset points",
                    va="center", ha="left" if side == "right" else "right", color=INK_2, fontsize=9)


def _legend_below(ax, ncol, title=None):
    """Legend under the plot area: it can never cover data."""
    ax.legend(loc="upper center", bbox_to_anchor=(0.5, -0.16), ncol=ncol, title=title, title_fontsize=9,
              handlelength=2.2, columnspacing=1.6)


def money(v: float) -> str:
    """$1,234 / −$1,234 (a true minus sign before the dollar sign)."""
    return f"−${-v:,.0f}" if v < 0 else f"${v:,.0f}"


def _dollars(ax):
    ax.yaxis.set_major_formatter(matplotlib.ticker.FuncFormatter(lambda v, _: money(v)))


def _zero(ax):
    ax.axhline(0, color=AXIS, linewidth=1, zorder=2)


def spread_vs_pnl(grid: pd.DataFrame, out: str, title_suffix: str = "") -> None:
    fig, ax = plt.subplots(figsize=(8, 5.2))
    limits = sorted(grid.max_inventory.unique())
    ends_x, ends_y, ends_l = [], [], []
    for i, lim in enumerate(limits):
        d = grid[grid.max_inventory == lim].sort_values("half_spread_cents")
        _line(ax, d.half_spread_cents, d.total_pnl, i, f"{lim:,} shares")
        # The lines converge at wide spreads; label them where they are furthest apart.
        ends_x.append(d.half_spread_cents.iloc[0]); ends_y.append(d.total_pnl.iloc[0]); ends_l.append(f"{lim:,}")
    _zero(ax)
    _dollars(ax)
    ax.set_xlabel("Half-spread (cents from the reservation price)")
    ax.set_ylabel("Total P&L for the day")
    ax.set_xticks(sorted(grid.half_spread_cents.unique()))
    ax.set_title("Total P&L by quoted spread and inventory limit" + title_suffix)
    ax.margins(x=0.14)
    _end_labels(ax, ends_x, ends_y, ends_l, side="left")
    _legend_below(ax, 4, "Inventory limit")
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def pnl_decomposition(grid: pd.DataFrame, limit: int, out: str, title_suffix: str = "") -> None:
    d = grid[grid.max_inventory == limit].sort_values("half_spread_cents")
    x = np.arange(len(d))
    w = 0.36
    fig, ax = plt.subplots(figsize=(8, 5.2))
    ax.bar(x - w / 2 - 0.01, d.spread_capture, w, color=SERIES[0], label="Spread capture", zorder=3)
    ax.bar(x + w / 2 + 0.01, d.inventory_pnl, w, color=SERIES[1], label="Inventory P&L", zorder=3)
    ax.plot(x, d.total_pnl, linestyle="none", marker="o", markersize=8, color=INK, markeredgecolor=SURFACE,
            markeredgewidth=2, label="Total", zorder=4)
    for xi, tot in zip(x, d.total_pnl):
        # Left of the dot: below zero that side is empty (the spread-capture bar is positive).
        ax.annotate(money(tot), (xi, tot), xytext=(-9, 0), textcoords="offset points",
                    ha="right", va="center", color=INK, fontsize=9)
    _zero(ax)
    _dollars(ax)
    ax.set_xticks(x, [f"{h:g}¢" for h in d.half_spread_cents])
    ax.set_xlabel("Half-spread")
    ax.set_ylabel("P&L for the day")
    ax.set_title(f"Where the P&L comes from (inventory limit {limit:,} shares)" + title_suffix)
    _legend_below(ax, 3)
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def markouts_by_spread(grid: pd.DataFrame, limit: int, out: str, title_suffix: str = "") -> None:
    d = grid[grid.max_inventory == limit].sort_values("half_spread_cents")
    cols = ["edge_cents", "markout_1s_cents", "markout_10s_cents", "markout_60s_cents"]
    xlabels = ["at fill\n(edge)", "+1 s", "+10 s", "+60 s"]
    x = np.arange(len(cols))
    fig, ax = plt.subplots(figsize=(8, 5.2))
    ends_y, ends_l = [], []
    for i, (_, row) in enumerate(d.iterrows()):
        ys = [row[c] for c in cols]
        _line(ax, x, ys, i, f"{row.half_spread_cents:g}¢")
        ends_y.append(ys[-1]); ends_l.append(f"{row.half_spread_cents:g}¢")
    _zero(ax)
    ax.set_xticks(x, xlabels)
    ax.set_ylabel("Cents per share (share-weighted)")
    ax.set_title(f"Markouts: value of a fill against the later mid (limit {limit:,})" + title_suffix)
    ax.margins(x=0.12)
    _end_labels(ax, [x[-1]] * len(ends_y), ends_y, ends_l)
    _legend_below(ax, 4, "Half-spread")
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def inventory_path(path: pd.DataFrame, limit: int, out: str, title: str) -> None:
    """Two stacked panels on one time axis: inventory, then marked P&L."""
    t = pd.to_datetime(path.ts, unit="ns")
    fig, (a1, a2) = plt.subplots(2, 1, figsize=(9, 6.4), sharex=True, gridspec_kw={"height_ratios": [1, 1]})
    fig.suptitle(title, x=0.01, ha="left", fontsize=12, fontweight="bold", color=INK)
    a1.plot(t, path.inventory, color=SERIES[0], linewidth=1.2, zorder=3)
    for y in (limit, -limit):
        a1.axhline(y, color=MUTED, linewidth=1, linestyle=(0, (4, 3)), zorder=2)
    a1.annotate(f"limit ±{limit:,}", (1.0, limit), xycoords=("axes fraction", "data"), xytext=(4, 0),
                textcoords="offset points", va="center", color=MUTED, fontsize=9)
    _zero(a1)
    a1.set_ylabel("Shares")
    a1.set_title("Inventory", fontsize=10, fontweight="normal", color=INK_2)
    a1.set_ylim(-limit * 1.12, limit * 1.12)
    a2.plot(t, path.total, color=SERIES[1], linewidth=1.5, zorder=3)
    _zero(a2)
    _dollars(a2)
    a2.set_ylabel("Marked P&L")
    a2.set_title("Cumulative P&L (cash + inventory at the mid)", fontsize=10, fontweight="normal", color=INK_2)
    a2.xaxis.set_major_formatter(matplotlib.dates.DateFormatter("%H:%M"))
    a2.set_xlabel("Time of day (feed time)")
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def sweep_chart(df: pd.DataFrame, xcol: str, xlabel: str, title: str, out: str, xticklabels=None) -> None:
    """Total P&L with its two sources, against one parameter."""
    d = df.sort_values(xcol)
    x = np.arange(len(d))
    fig, ax = plt.subplots(figsize=(8, 5.2))
    series = [("total_pnl", "Total P&L"), ("spread_capture", "Spread capture"), ("inventory_pnl", "Inventory P&L")]
    for i, (col, label) in enumerate(series):
        _line(ax, x, d[col], i, label)
    _zero(ax)
    _dollars(ax)
    ax.set_xticks(x, xticklabels if xticklabels is not None else [f"{v:g}" for v in d[xcol]])
    ax.set_xlabel(xlabel)
    ax.set_ylabel("P&L for the day")
    ax.set_title(title)
    ax.margins(x=0.15)
    _end_labels(ax, [x[-1]] * 3, [d[c].iloc[-1] for c, _ in series], [l for _, l in series])
    _legend_below(ax, 3)
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)
