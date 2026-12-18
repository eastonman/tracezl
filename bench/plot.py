#!/usr/bin/env python3
"""Deterministic, zero-dependency SVG chart generator for tracezl benchmarks.

Reads committed measurements from bench/results/benchmarks.json and renders
paired light and dark SVG figures into docs/assets/.

Usage:
    python3 bench/plot.py           # Generate/update all SVG charts
    python3 bench/plot.py --check   # Exit non-zero if committed SVGs are stale
"""

from __future__ import annotations

import argparse
import html
import json
import math
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parent.parent
DATA_PATH = ROOT / "bench" / "results" / "benchmarks.json"
ASSETS_DIR = ROOT / "docs" / "assets"

FONT_SANS = (
    "-apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, Helvetica, Arial, sans-serif"
)
FONT_MONO = (
    "ui-monospace, SFMono-Regular, 'SF Mono', Menlo, Consolas, 'Liberation Mono', monospace"
)

THEMES: dict[str, dict[str, str]] = {
    "light": {
        "bg": "#ffffff",
        "card_border": "#e2e8f0",
        "panel_bg": "#f8fafc",
        "grid": "#e2e8f0",
        "grid_minor": "#f1f5f9",
        "axis": "#cbd5e1",
        "ink": "#0f172a",
        "ink_muted": "#475569",
        "ink_subtle": "#64748b",
        "stem": "#94a3b8",
        "tracezl_default": "#0072b2",  # Okabe-Ito blue
        "tracezl_max": "#3730a3",  # Deep indigo
        "tracezl_fast": "#56b4e9",  # Okabe-Ito sky blue
        "xz": "#d55e00",  # Okabe-Ito vermillion/orange
        "zstd15": "#009e73",  # Okabe-Ito bluish green
        "zstd3": "#14b8a6",  # Teal
        "lz4": "#94a3b8",  # Cool gray
        "gain_bg": "#ecfdf5",
        "gain_border": "#a7f3d0",
        "gain_fg": "#047857",
        "floor_line": "#64748b",
        "box_fill": "#f8fafc",
        "box_accent": "#eff6ff",
        "box_accent_border": "#93c5fd",
        "arrow": "#64748b",
    },
    "dark": {
        "bg": "#0d1117",
        "card_border": "#30363d",
        "panel_bg": "#161b22",
        "grid": "#21262d",
        "grid_minor": "#161b22",
        "axis": "#30363d",
        "ink": "#e6edf3",
        "ink_muted": "#9ea7b3",
        "ink_subtle": "#8b949e",
        "stem": "#484f58",
        "tracezl_default": "#58a6ff",
        "tracezl_max": "#a5b4fc",
        "tracezl_fast": "#79c0ff",
        "xz": "#f0883e",
        "zstd15": "#3fb950",
        "zstd3": "#2dd4bf",
        "lz4": "#6e7681",
        "gain_bg": "#0f2e1f",
        "gain_border": "#238636",
        "gain_fg": "#56d364",
        "floor_line": "#8b949e",
        "box_fill": "#161b22",
        "box_accent": "#13233a",
        "box_accent_border": "#388bfd",
        "arrow": "#8b949e",
    },
}


def esc(text: str) -> str:
    return html.escape(text, quote=True)


def svg_open(width: int, height: int, title: str, theme: dict[str, str]) -> list[str]:
    return [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
        f'viewBox="0 0 {width} {height}" role="img" aria-label="{esc(title)}">',
        f"  <title>{esc(title)}</title>",
        "  <style>",
        f"    .sans {{ font-family: {FONT_SANS}; }}",
        f"    .mono {{ font-family: {FONT_MONO}; }}",
        "  </style>",
        f'  <rect x="0.5" y="0.5" width="{width - 1}" height="{height - 1}" rx="12" '
        f'fill="{theme["bg"]}" stroke="{theme["card_border"]}"/>',
    ]


def svg_close(lines: list[str]) -> str:
    lines.append("</svg>")
    return "\n".join(lines) + "\n"


def geomean(vals: list[float]) -> float:
    return math.exp(sum(math.log(v) for v in vals) / len(vals))


def render_hero_16m_bpi(data: dict[str, Any], theme: dict[str, str]) -> str:
    """Chart A: Dumbbell plot of bits/instruction (linear from 0, lower is better)."""
    w, h = 920, 448
    lines = svg_open(
        w,
        h,
        "tracezl vs xz -6 compression efficiency in bits per instruction across 7 workloads",
        theme,
    )

    # Header
    lines.append(
        f'  <text x="32" y="38" class="sans" font-size="18" font-weight="700" '
        f'fill="{theme["ink"]}">Bits per Instruction: tracezl vs. xz -6 (Lower Is Better)</text>'
    )
    lines.append(
        f'  <text x="32" y="59" class="sans" font-size="12.5" fill="{theme["ink_muted"]}">'
        f"7 representative 16 MiB traces · linear scale from 0 · sorted by size reduction over xz -6</text>"
    )

    # Legend (top right)
    leg_y = 38
    leg_items = [
        (515, theme["tracezl_max"], "hollow", "tracezl max"),
        (615, theme["tracezl_default"], "solid", "tracezl default (ACE)"),
        (775, theme["xz"], "solid", "xz -6"),
    ]
    for lx, col, style, label in leg_items:
        if style == "hollow":
            lines.append(
                f'  <circle cx="{lx}" cy="{leg_y - 4}" r="5" fill="{theme["bg"]}" '
                f'stroke="{col}" stroke-width="2.2"/>'
            )
        else:
            lines.append(f'  <circle cx="{lx}" cy="{leg_y - 4}" r="5.2" fill="{col}"/>')
        lines.append(
            f'  <text x="{lx + 11}" y="{leg_y}" class="sans" font-size="12" '
            f'fill="{theme["ink_muted"]}">{esc(label)}</text>'
        )

    rows = sorted(
        data["corpus_16m"],
        key=lambda r: r["xz_6"]["bpi"] / r["tracezl_default"]["bpi"],
        reverse=True,
    )

    left_x = 160.0
    right_x = 760.0
    max_bpi = 4.5
    top_y = 92.0
    row_h = 40.0

    def x_of(bpi: float) -> float:
        return left_x + (bpi / max_bpi) * (right_x - left_x)

    # Gridlines (0.0 to 4.5)
    for tick in [0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0, 4.5]:
        tx = x_of(tick)
        col = theme["axis"] if tick == 0.0 else theme["grid"]
        lines.append(
            f'  <line x1="{tx:.1f}" y1="{top_y - 10:.1f}" x2="{tx:.1f}" '
            f'y2="{top_y + len(rows) * row_h - 6:.1f}" stroke="{col}" '
            f'stroke-width="{1.2 if tick == 0.0 else 1.0}"/>'
        )
        if tick in (0.0, 1.0, 2.0, 3.0, 4.0):
            lines.append(
                f'  <text x="{tx:.1f}" y="{top_y + len(rows) * row_h + 14:.1f}" '
                f'text-anchor="middle" class="mono" font-size="11.5" '
                f'fill="{theme["ink_subtle"]}">{tick:.1f}</text>'
            )

    lines.append(
        f'  <text x="{(left_x + right_x) / 2:.1f}" y="{top_y + len(rows) * row_h + 33:.1f}" '
        f'text-anchor="middle" class="sans" font-size="12" fill="{theme["ink_muted"]}">'
        f"Compressed bits per 64-byte instruction (bpi)</text>"
    )

    # Column header for right multiplier badge
    lines.append(
        f'  <text x="838" y="{top_y - 14:.1f}" text-anchor="middle" class="sans" '
        f'font-size="11.5" font-weight="600" fill="{theme["ink_subtle"]}">vs. xz -6</text>'
    )

    for idx, row in enumerate(rows):
        cy = top_y + idx * row_h + 16.0
        b_max = row["tracezl_max"]["bpi"]
        b_def = row["tracezl_default"]["bpi"]
        b_xz = row["xz_6"]["bpi"]
        gain = b_xz / b_def

        if idx % 2 == 1:
            lines.append(
                f'  <rect x="24" y="{cy - 18:.1f}" width="{w - 48}" height="{row_h - 4:.1f}" '
                f'rx="6" fill="{theme["panel_bg"]}" opacity="0.6"/>'
            )

        # Row label
        lines.append(
            f'  <text x="{left_x - 14:.1f}" y="{cy + 4:.1f}" text-anchor="end" '
            f'class="mono" font-size="12.5" font-weight="600" fill="{theme["ink"]}">'
            f'{esc(row["name"])}</text>'
        )

        x_max = x_of(b_max)
        x_def = x_of(b_def)
        x_xz = x_of(b_xz)

        # Connecting stem (default -> xz)
        lines.append(
            f'  <line x1="{x_def:.1f}" y1="{cy:.1f}" x2="{x_xz:.1f}" y2="{cy:.1f}" '
            f'stroke="{theme["stem"]}" stroke-width="2.4" stroke-linecap="round"/>'
        )
        # Short stem (max -> default)
        lines.append(
            f'  <line x1="{x_max:.1f}" y1="{cy:.1f}" x2="{x_def:.1f}" y2="{cy:.1f}" '
            f'stroke="{theme["tracezl_max"]}" stroke-width="1.6" stroke-dasharray="2,2"/>'
        )

        # Points
        lines.append(
            f'  <circle cx="{x_xz:.1f}" cy="{cy:.1f}" r="5.5" fill="{theme["xz"]}"/>'
        )
        lines.append(
            f'  <circle cx="{x_max:.1f}" cy="{cy:.1f}" r="4.6" fill="{theme["bg"]}" '
            f'stroke="{theme["tracezl_max"]}" stroke-width="2.0"/>'
        )
        lines.append(
            f'  <circle cx="{x_def:.1f}" cy="{cy:.1f}" r="6.0" fill="{theme["tracezl_default"]}"/>'
        )

        # Direct value annotations in plain ink
        def_label_x = x_def + 10.0 if (x_xz - x_def) > 62.0 else x_max - 10.0
        def_anchor = "start" if (x_xz - x_def) > 62.0 else "end"
        lines.append(
            f'  <text x="{def_label_x:.1f}" y="{cy - 9:.1f}" text-anchor="{def_anchor}" '
            f'class="mono" font-size="11" fill="{theme["ink"]}">{b_def:.2f}</text>'
        )
        lines.append(
            f'  <text x="{x_xz + 10:.1f}" y="{cy + 4:.1f}" text-anchor="start" '
            f'class="mono" font-size="11" fill="{theme["ink_muted"]}">{b_xz:.2f}</text>'
        )

        # Right multiplier badge
        pill_x = 800.0
        pill_w = 76.0
        lines.append(
            f'  <rect x="{pill_x:.1f}" y="{cy - 11:.1f}" width="{pill_w:.1f}" height="22" '
            f'rx="11" fill="{theme["gain_bg"]}" stroke="{theme["gain_border"]}"/>'
        )
        lines.append(
            f'  <text x="{pill_x + pill_w / 2:.1f}" y="{cy + 4:.1f}" text-anchor="middle" '
            f'class="mono" font-size="11.5" font-weight="700" fill="{theme["gain_fg"]}">'
            f"{gain:.1f}x</text>"
        )

    # Footer
    lines.append(
        f'  <text x="32" y="{h - 14}" class="sans" font-size="11" fill="{theme["ink_subtle"]}">'
        f'Measured 1T pinned core 0 (taskset -c 0) · 4 MiB TZL1 frames · {esc(data["meta"]["version"])}'
        f"</text>"
    )
    return svg_close(lines)


def render_tradeoff_16m(data: dict[str, Any], theme: dict[str, str]) -> str:
    """Chart B: Side-by-side Compression & Decompression Speed vs GeoMean bpi (log-log)."""
    w, h = 920, 410
    lines = svg_open(
        w,
        h,
        "Compression and decompression throughput vs bits per instruction trade-off",
        theme,
    )

    lines.append(
        f'  <text x="32" y="36" class="sans" font-size="18" font-weight="700" '
        f'fill="{theme["ink"]}">Speed vs. Size Trade-off (7-Workload Geometric Mean)</text>'
    )
    lines.append(
        f'  <text x="32" y="57" class="sans" font-size="12.5" fill="{theme["ink_muted"]}">'
        f"Bottom-right is better (fewer bits/instr, higher MiB/s) · whiskers show min–max range across 7 traces</text>"
    )

    tools = [
        ("tracezl_max", "tracezl max", theme["tracezl_max"], "hollow"),
        ("tracezl_default", "tracezl default (ACE)", theme["tracezl_default"], "solid"),
        ("tracezl_fast", "tracezl fast", theme["tracezl_fast"], "solid"),
        ("xz_6", "xz -6", theme["xz"], "solid"),
        ("zstd_15", "zstd -15", theme["zstd15"], "solid"),
        ("zstd_3", "zstd -3", theme["zstd3"], "solid"),
        ("lz4_1", "lz4 -1", theme["lz4"], "solid"),
    ]

    stats: list[dict[str, Any]] = []
    for key, label, col, style in tools:
        bpis = [r[key]["bpi"] for r in data["corpus_16m"]]
        comps = [r[key]["comp_mibs"] for r in data["corpus_16m"]]
        decomps = [r[key]["decomp_mibs"] for r in data["corpus_16m"]]
        stats.append(
            {
                "key": key,
                "label": label,
                "col": col,
                "style": style,
                "bpi": geomean(bpis),
                "comp": geomean(comps),
                "comp_min": min(comps),
                "comp_max": max(comps),
                "decomp": geomean(decomps),
                "decomp_min": min(decomps),
                "decomp_max": max(decomps),
            }
        )

    # Shared y-axis: bpi log10 from 0.4 to 30.0 (lower bpi at bottom -> bottom-right is optimal!)
    y_top = 86.0
    y_bot = 330.0
    bpi_min_log = math.log10(0.4)
    bpi_max_log = math.log10(30.0)

    def y_of_bpi(bpi: float) -> float:
        frac = (math.log10(bpi) - bpi_min_log) / (bpi_max_log - bpi_min_log)
        return y_bot - frac * (y_bot - y_top)

    panels = [
        (
            "1T Compression Throughput (MiB/s)",
            86.0,
            468.0,
            3.0,
            2000.0,
            [5, 10, 50, 100, 500, 1000],
            "comp",
            False,
        ),
        (
            "1T Decompression Throughput (MiB/s)",
            524.0,
            888.0,
            400.0,
            3500.0,
            [500, 1000, 2000, 3000],
            "decomp",
            True,
        ),
    ]

    # Shared horizontal bpi gridlines
    y_ticks = [0.5, 1.0, 2.0, 5.0, 10.0, 20.0]
    for yt in y_ticks:
        yy = y_of_bpi(yt)
        lines.append(
            f'  <text x="74" y="{yy + 4:.1f}" text-anchor="end" class="mono" '
            f'font-size="11" fill="{theme["ink_subtle"]}">{yt:g}</text>'
        )

    lines.append(
        f'  <text x="26" y="{(y_top + y_bot) / 2:.1f}" text-anchor="middle" '
        f'transform="rotate(-90 26 {(y_top + y_bot) / 2:.1f})" class="sans" '
        f'font-size="12" fill="{theme["ink_muted"]}">GeoMean bits / instruction (log)</text>'
    )

    # Custom label offsets (dx, dy, anchor) per panel to prevent any overlap
    label_offsets_comp = {
        "tracezl_max": (0, -12, "middle"),
        "tracezl_default": (-10, 17, "end"),
        "tracezl_fast": (10, -10, "start"),
        "xz_6": (10, 4, "start"),
        "zstd_15": (0, -12, "middle"),
        "zstd_3": (-10, -10, "end"),
        "lz4_1": (-10, 4, "end"),
    }
    label_offsets_decomp = {
        "tracezl_max": (10, 14, "start"),
        "tracezl_default": (12, -2, "start"),
        "tracezl_fast": (10, -12, "start"),
        "xz_6": (0, -12, "middle"),
        "zstd_15": (0, 18, "middle"),
        "zstd_3": (0, -12, "middle"),
        "lz4_1": (12, 4, "start"),
    }

    for title, px0, px1, xmin, xmax, xticks, metric, show_floor in panels:
        lines.append(
            f'  <rect x="{px0:.1f}" y="{y_top:.1f}" width="{px1 - px0:.1f}" '
            f'height="{y_bot - y_top:.1f}" fill="{theme["panel_bg"]}" '
            f'stroke="{theme["axis"]}" rx="6"/>'
        )
        lines.append(
            f'  <text x="{(px0 + px1) / 2:.1f}" y="{y_top - 8:.1f}" text-anchor="middle" '
            f'class="sans" font-size="12.5" font-weight="600" fill="{theme["ink"]}">'
            f"{esc(title)}</text>"
        )

        xmin_l = math.log10(xmin)
        xmax_l = math.log10(xmax)

        def x_of(val: float) -> float:
            frac = (math.log10(val) - xmin_l) / (xmax_l - xmin_l)
            return px0 + frac * (px1 - px0)

        for yt in y_ticks:
            yy = y_of_bpi(yt)
            lines.append(
                f'  <line x1="{px0:.1f}" y1="{yy:.1f}" x2="{px1:.1f}" y2="{yy:.1f}" '
                f'stroke="{theme["grid"]}" stroke-width="1"/>'
            )

        for xt in xticks:
            xx = x_of(float(xt))
            lines.append(
                f'  <line x1="{xx:.1f}" y1="{y_top:.1f}" x2="{xx:.1f}" y2="{y_bot:.1f}" '
                f'stroke="{theme["grid"]}" stroke-width="1"/>'
            )
            lines.append(
                f'  <text x="{xx:.1f}" y="{y_bot + 17:.1f}" text-anchor="middle" '
                f'class="mono" font-size="11" fill="{theme["ink_subtle"]}">{xt}</text>'
            )

        if show_floor:
            fx = x_of(500.0)
            lines.append(
                f'  <line x1="{fx:.1f}" y1="{y_top:.1f}" x2="{fx:.1f}" y2="{y_bot:.1f}" '
                f'stroke="{theme["floor_line"]}" stroke-width="1.3" stroke-dasharray="4,4"/>'
            )
            lines.append(
                f'  <text x="{fx + 6:.1f}" y="{y_top + 16:.1f}" class="sans" '
                f'font-size="10.5" fill="{theme["ink_subtle"]}">500 MiB/s floor</text>'
            )

        offsets = label_offsets_comp if metric == "comp" else label_offsets_decomp

        for st in stats:
            yy = y_of_bpi(st["bpi"])
            xx = x_of(st[metric])
            xlo = x_of(st[f"{metric}_min"])
            xhi = x_of(st[f"{metric}_max"])

            # Range whisker
            lines.append(
                f'  <line x1="{xlo:.1f}" y1="{yy:.1f}" x2="{xhi:.1f}" y2="{yy:.1f}" '
                f'stroke="{st["col"]}" stroke-width="1.6" opacity="0.55"/>'
            )
            lines.append(
                f'  <line x1="{xlo:.1f}" y1="{yy - 3:.1f}" x2="{xlo:.1f}" y2="{yy + 3:.1f}" '
                f'stroke="{st["col"]}" stroke-width="1.4" opacity="0.55"/>'
            )
            lines.append(
                f'  <line x1="{xhi:.1f}" y1="{yy - 3:.1f}" x2="{xhi:.1f}" y2="{yy + 3:.1f}" '
                f'stroke="{st["col"]}" stroke-width="1.4" opacity="0.55"/>'
            )

            # Marker
            if st["style"] == "hollow":
                lines.append(
                    f'  <circle cx="{xx:.1f}" cy="{yy:.1f}" r="5.6" fill="{theme["panel_bg"]}" '
                    f'stroke="{st["col"]}" stroke-width="2.4"/>'
                )
            else:
                lines.append(
                    f'  <circle cx="{xx:.1f}" cy="{yy:.1f}" r="5.8" fill="{st["col"]}"/>'
                )

            dx, dy, anchor = offsets[st["key"]]
            weight = "600" if st["key"].startswith("tracezl") else "400"
            lines.append(
                f'  <text x="{xx + dx:.1f}" y="{yy + dy:.1f}" text-anchor="{anchor}" '
                f'class="sans" font-size="11" font-weight="{weight}" '
                f'fill="{theme["ink"]}">{esc(st["label"])}</text>'
            )

    lines.append(
        f'  <text x="32" y="{h - 14}" class="sans" font-size="11" fill="{theme["ink_subtle"]}">'
        f"Note: tracezl decode is measured via stdout pipe (-c -q); xz/zstd/lz4 via file decode. "
        f"Full-trace tracezl pipe decode reaches 933–2,301 MiB/s.</text>"
    )
    return svg_close(lines)


def render_full_traces(data: dict[str, Any], theme: dict[str, str]) -> str:
    """Chart C: Dumbbell plot on log MiB scale for all 6 full 119.21 GiB DPC3 traces."""
    w, h = 920, 416
    lines = svg_open(
        w,
        h,
        "Full 119.21 GiB DPC3 traces: compressed archive size vs original xz",
        theme,
    )

    lines.append(
        f'  <text x="32" y="36" class="sans" font-size="18" font-weight="700" '
        f'fill="{theme["ink"]}">Full 119.21 GiB DPC3 Traces: Archive Size vs. Original .xz</text>'
    )
    lines.append(
        f'  <text x="32" y="57" class="sans" font-size="12.5" fill="{theme["ink_muted"]}">'
        f"Complete 2B-instruction traces · 256 MiB archival frames (bzip2 max at 64 MiB) · log MiB dot scale</text>"
    )

    # Legend
    leg_y = 36
    leg_items = [
        (548, theme["tracezl_max"], "hollow", "tracezl max"),
        (652, theme["tracezl_default"], "solid", "tracezl default"),
        (782, theme["xz"], "solid", "Original .xz"),
    ]
    for lx, col, style, label in leg_items:
        if style == "hollow":
            lines.append(
                f'  <circle cx="{lx}" cy="{leg_y - 4}" r="5" fill="{theme["bg"]}" '
                f'stroke="{col}" stroke-width="2.2"/>'
            )
        else:
            lines.append(f'  <circle cx="{lx}" cy="{leg_y - 4}" r="5.2" fill="{col}"/>')
        lines.append(
            f'  <text x="{lx + 11}" y="{leg_y}" class="sans" font-size="12" '
            f'fill="{theme["ink_muted"]}">{esc(label)}</text>'
        )

    rows = data["full_dpc3_119g"]
    left_x = 182.0
    right_x = 640.0
    top_y = 92.0
    row_h = 40.0
    min_l = math.log10(4.0)
    max_l = math.log10(1550.0)

    def x_of(mib: float) -> float:
        return left_x + (math.log10(mib) - min_l) / (max_l - min_l) * (right_x - left_x)

    for tick in [5, 10, 25, 50, 100, 250, 500, 1000]:
        tx = x_of(float(tick))
        lines.append(
            f'  <line x1="{tx:.1f}" y1="{top_y - 10:.1f}" x2="{tx:.1f}" '
            f'y2="{top_y + len(rows) * row_h - 6:.1f}" stroke="{theme["grid"]}" stroke-width="1"/>'
        )
        if tick in (5, 10, 50, 100, 500, 1000):
            lines.append(
                f'  <text x="{tx:.1f}" y="{top_y + len(rows) * row_h + 14:.1f}" '
                f'text-anchor="middle" class="mono" font-size="11" '
                f'fill="{theme["ink_subtle"]}">{tick} MiB</text>'
            )

    lines.append(
        f'  <text x="{(left_x + right_x) / 2:.1f}" y="{top_y + len(rows) * row_h + 33:.1f}" '
        f'text-anchor="middle" class="sans" font-size="12" fill="{theme["ink_muted"]}">'
        f"Compressed archive size (MiB, log scale — lower is better)</text>"
    )
    lines.append(
        f'  <text x="734" y="{top_y - 14:.1f}" text-anchor="middle" class="sans" '
        f'font-size="11.5" font-weight="600" fill="{theme["ink_subtle"]}">Best vs. .xz</text>'
    )
    lines.append(
        f'  <text x="854" y="{top_y - 14:.1f}" text-anchor="middle" class="sans" '
        f'font-size="11.5" font-weight="600" fill="{theme["ink_subtle"]}">1T Pipe</text>'
    )

    for idx, row in enumerate(rows):
        cy = top_y + idx * row_h + 16.0
        if idx % 2 == 1:
            lines.append(
                f'  <rect x="24" y="{cy - 18:.1f}" width="{w - 48}" height="{row_h - 4:.1f}" '
                f'rx="6" fill="{theme["panel_bg"]}" opacity="0.6"/>'
            )

        lines.append(
            f'  <text x="{left_x - 14:.1f}" y="{cy + 4:.1f}" text-anchor="end" '
            f'class="mono" font-size="12" font-weight="600" fill="{theme["ink"]}">'
            f'{esc(row["name"])}</text>'
        )

        xz_mib = row["xz_mib"]
        def_mib = row["default_256m"]["mib"]
        max_entry = row.get("max")
        best_mib = max_entry["mib"] if max_entry else def_mib
        best_decomp = max_entry["decomp_mibs"] if max_entry else row["default_256m"]["decomp_mibs"]
        gain = xz_mib / best_mib

        x_xz = x_of(xz_mib)
        x_def = x_of(def_mib)
        x_best = x_of(best_mib)

        lines.append(
            f'  <line x1="{x_best:.1f}" y1="{cy:.1f}" x2="{x_xz:.1f}" y2="{cy:.1f}" '
            f'stroke="{theme["stem"]}" stroke-width="2.4" stroke-linecap="round"/>'
        )
        lines.append(
            f'  <circle cx="{x_xz:.1f}" cy="{cy:.1f}" r="5.5" fill="{theme["xz"]}"/>'
        )
        lines.append(
            f'  <circle cx="{x_def:.1f}" cy="{cy:.1f}" r="6.0" fill="{theme["tracezl_default"]}"/>'
        )
        if max_entry:
            lines.append(
                f'  <circle cx="{x_best:.1f}" cy="{cy:.1f}" r="5.4" fill="{theme["bg"]}" '
                f'stroke="{theme["tracezl_max"]}" stroke-width="2.4"/>'
            )

        # Direct labels in plain ink
        best_str = f"{best_mib:.2f}" if best_mib < 10 else f"{best_mib:.1f}"
        xz_str = f"{xz_mib:.0f}" if xz_mib >= 100 else f"{xz_mib:.1f}"
        if max_entry:
            lines.append(
                f'  <text x="{x_best:.1f}" y="{cy - 9:.1f}" text-anchor="middle" '
                f'class="mono" font-size="10.5" fill="{theme["ink"]}">{best_str}</text>'
            )
        else:
            lines.append(
                f'  <text x="{x_def - 10:.1f}" y="{cy + 4:.1f}" text-anchor="end" '
                f'class="mono" font-size="10.5" fill="{theme["ink"]}">{best_str}</text>'
            )
        lines.append(
            f'  <text x="{x_xz + 9:.1f}" y="{cy + 4:.1f}" text-anchor="start" '
            f'class="mono" font-size="10.5" fill="{theme["ink_muted"]}">{xz_str}</text>'
        )

        # Multiplier pill
        pill_x = 678.0
        pill_w = 112.0
        gain_text = f"{gain:.0f}x" if gain >= 100 else f"{gain:.1f}x"
        lines.append(
            f'  <rect x="{pill_x:.1f}" y="{cy - 11:.1f}" width="{pill_w:.1f}" height="22" '
            f'rx="11" fill="{theme["gain_bg"]}" stroke="{theme["gain_border"]}"/>'
        )
        lines.append(
            f'  <text x="{pill_x + pill_w / 2:.1f}" y="{cy + 4:.1f}" text-anchor="middle" '
            f'class="mono" font-size="11" font-weight="700" fill="{theme["gain_fg"]}">'
            f"{gain_text} smaller</text>"
        )

        # 1T pipe decode throughput
        lines.append(
            f'  <text x="896" y="{cy + 4:.1f}" text-anchor="end" class="mono" '
            f'font-size="11.5" fill="{theme["ink_muted"]}">{best_decomp:,.0f} MiB/s</text>'
        )

    lines.append(
        f'  <text x="32" y="{h - 14}" class="sans" font-size="11" fill="{theme["ink_subtle"]}">'
        f"Every .tzl verified lossless · 1T peak decode RSS ~285 MiB at 256M frames (~81 MiB at 64M) · "
        f'{esc(data["meta"]["version"])}</text>'
    )
    return svg_close(lines)


def render_framesize_scaling(data: dict[str, Any], theme: dict[str, str]) -> str:
    """Chart D: Frame-size scaling (log-log line chart) with RSS as 2nd x-axis label row."""
    w, h = 920, 390
    lines = svg_open(
        w,
        h,
        "Frame size scaling from 4 MiB to 512 MiB: bits per instruction vs frame size and RSS",
        theme,
    )

    lines.append(
        f'  <text x="32" y="36" class="sans" font-size="18" font-weight="700" '
        f'fill="{theme["ink"]}">Frame-Size Scaling: Archival Density vs. Decoder Memory</text>'
    )
    lines.append(
        f'  <text x="32" y="57" class="sans" font-size="12.5" fill="{theme["ink_muted"]}">'
        f"Larger frames amortize predictor warm-up; 1T decode peak RSS scales linearly (~1.1x frame size)</text>"
    )

    px0, px1 = 92.0, 680.0
    py0, py1 = 84.0, 304.0
    lines.append(
        f'  <rect x="{px0:.1f}" y="{py0:.1f}" width="{px1 - px0:.1f}" '
        f'height="{py1 - py0:.1f}" fill="{theme["panel_bg"]}" '
        f'stroke="{theme["axis"]}" rx="6"/>'
    )

    frame_ticks = [
        (4, "4M", "~10M"),
        (16, "16M", "~22M"),
        (64, "64M", "~75M"),
        (128, "128M", "~145M"),
        (256, "256M", "~285M"),
        (512, "512M", "~545M"),
    ]
    xmin_l = math.log2(3.0)
    xmax_l = math.log2(680.0)
    ymin_l = math.log10(0.03)
    ymax_l = math.log10(1.0)

    def x_of(mb: float) -> float:
        return px0 + (math.log2(mb) - xmin_l) / (xmax_l - xmin_l) * (px1 - px0)

    def y_of(bpi: float) -> float:
        return py1 - (math.log10(bpi) - ymin_l) / (ymax_l - ymin_l) * (py1 - py0)

    # Y gridlines
    for yt in [0.04, 0.08, 0.15, 0.3, 0.6, 1.0]:
        yy = y_of(yt)
        lines.append(
            f'  <line x1="{px0:.1f}" y1="{yy:.1f}" x2="{px1:.1f}" y2="{yy:.1f}" '
            f'stroke="{theme["grid"]}" stroke-width="1"/>'
        )
        lines.append(
            f'  <text x="{px0 - 10:.1f}" y="{yy + 4:.1f}" text-anchor="end" '
            f'class="mono" font-size="11" fill="{theme["ink_subtle"]}">{yt:g}</text>'
        )

    lines.append(
        f'  <text x="28" y="{(py0 + py1) / 2:.1f}" text-anchor="middle" '
        f'transform="rotate(-90 28 {(py0 + py1) / 2:.1f})" class="sans" '
        f'font-size="12" fill="{theme["ink_muted"]}">bits / instruction (log, lower is better)</text>'
    )

    # X gridlines + dual-row labels (Frame size + 1T Peak RSS)
    for mb, lbl, rss_lbl in frame_ticks:
        xx = x_of(float(mb))
        lines.append(
            f'  <line x1="{xx:.1f}" y1="{py0:.1f}" x2="{xx:.1f}" y2="{py1:.1f}" '
            f'stroke="{theme["grid"]}" stroke-width="1"/>'
        )
        lines.append(
            f'  <text x="{xx:.1f}" y="{py1 + 18:.1f}" text-anchor="middle" '
            f'class="mono" font-size="11.5" font-weight="600" fill="{theme["ink"]}">{lbl}</text>'
        )
        lines.append(
            f'  <text x="{xx:.1f}" y="{py1 + 34:.1f}" text-anchor="middle" '
            f'class="mono" font-size="10.5" fill="{theme["ink_subtle"]}">{rss_lbl}</text>'
        )

    lines.append(
        f'  <text x="{px0 - 10:.1f}" y="{py1 + 18:.1f}" text-anchor="end" '
        f'class="sans" font-size="10.5" fill="{theme["ink_muted"]}">Frame:</text>'
    )
    lines.append(
        f'  <text x="{px0 - 10:.1f}" y="{py1 + 34:.1f}" text-anchor="end" '
        f'class="sans" font-size="10.5" fill="{theme["ink_subtle"]}">1T RSS:</text>'
    )

    # Reference line: original bwaves .xz (0.158 bpi)
    y_xz = y_of(0.158)
    lines.append(
        f'  <line x1="{px0:.1f}" y1="{y_xz:.1f}" x2="{px1:.1f}" y2="{y_xz:.1f}" '
        f'stroke="{theme["xz"]}" stroke-width="1.5" stroke-dasharray="6,4"/>'
    )
    lines.append(
        f'  <text x="{px0 + 8:.1f}" y="{y_xz - 6:.1f}" class="sans" font-size="11" '
        f'fill="{theme["xz"]}">bwaves original .xz (0.158 bpi · 3,231x)</text>'
    )

    series_spec = [
        ("bwaves_default", "bwaves (119 GiB) · default", theme["tracezl_default"], False, "solid"),
        ("bwaves_max", "bwaves (119 GiB) · max", theme["tracezl_max"], False, "hollow"),
        ("test_default", "test.trace (500 MiB) · default", theme["tracezl_fast"], True, "solid"),
        ("test_max", "test.trace (500 MiB) · max", theme["zstd15"], True, "hollow"),
    ]

    scaling = data["framesize_scaling"]
    for key, label, col, dashed, marker in series_spec:
        pts = scaling[key]
        coords = [(x_of(p["frame_mib"]), y_of(p["bpi"]), p) for p in pts]
        d_str = " ".join(
            f'{"M" if i == 0 else "L"} {cx:.1f} {cy:.1f}'
            for i, (cx, cy, _) in enumerate(coords)
        )
        dash_attr = ' stroke-dasharray="5,4"' if dashed else ""
        lines.append(
            f'  <path d="{d_str}" fill="none" stroke="{col}" stroke-width="2.4"{dash_attr}/>'
        )
        for cx, cy, _ in coords:
            if marker == "hollow":
                lines.append(
                    f'  <circle cx="{cx:.1f}" cy="{cy:.1f}" r="4.8" fill="{theme["panel_bg"]}" '
                    f'stroke="{col}" stroke-width="2.2"/>'
                )
            else:
                lines.append(f'  <circle cx="{cx:.1f}" cy="{cy:.1f}" r="4.8" fill="{col}"/>')

        # Endpoint annotation on the final point
        lx, ly, last_p = coords[-1]
        if key == "bwaves_max":
            lines.append(
                f'  <text x="{lx - 10:.1f}" y="{ly + 4:.1f}" text-anchor="end" class="mono" '
                f'font-size="11" font-weight="700" fill="{theme["ink"]}">0.041 (12,404x)</text>'
            )
        elif key == "test_max":
            lines.append(
                f'  <text x="{lx - 6:.1f}" y="{ly + 19:.1f}" text-anchor="end" class="mono" '
                f'font-size="11" font-weight="700" fill="{theme["ink"]}">0.084 (6,102x)</text>'
            )
        elif key == "bwaves_default":
            lines.append(
                f'  <text x="{lx + 6:.1f}" y="{ly - 11:.1f}" text-anchor="start" class="mono" '
                f'font-size="10.5" fill="{theme["ink_muted"]}">0.106 (4,828x)</text>'
            )
        elif key == "test_default":
            lines.append(
                f'  <text x="{lx - 8:.1f}" y="{ly - 10:.1f}" text-anchor="end" class="mono" '
                f'font-size="10.5" fill="{theme["ink_muted"]}">0.220 (2,331x)</text>'
            )

    # Clean right-hand legend box
    lx0 = 700.0
    ly0 = 96.0
    lines.append(
        f'  <text x="{lx0:.1f}" y="{ly0:.1f}" class="sans" font-size="12" '
        f'font-weight="700" fill="{theme["ink"]}">Series</text>'
    )
    for idx, (_, label, col, dashed, marker) in enumerate(series_spec):
        yy = ly0 + 26 + idx * 30
        dash_attr = ' stroke-dasharray="4,3"' if dashed else ""
        lines.append(
            f'  <line x1="{lx0:.1f}" y1="{yy:.1f}" x2="{lx0 + 22:.1f}" y2="{yy:.1f}" '
            f'stroke="{col}" stroke-width="2.4"{dash_attr}/>'
        )
        if marker == "hollow":
            lines.append(
                f'  <circle cx="{lx0 + 11:.1f}" cy="{yy:.1f}" r="4.2" fill="{theme["bg"]}" '
                f'stroke="{col}" stroke-width="2.0"/>'
            )
        else:
            lines.append(
                f'  <circle cx="{lx0 + 11:.1f}" cy="{yy:.1f}" r="4.2" fill="{col}"/>'
            )
        lines.append(
            f'  <text x="{lx0 + 30:.1f}" y="{yy + 4:.1f}" class="sans" font-size="11.5" '
            f'fill="{theme["ink_muted"]}">{esc(label)}</text>'
        )

    # Recommendation callout below legend
    cy_box = 236.0
    lines.append(
        f'  <rect x="{lx0:.1f}" y="{cy_box:.1f}" width="196" height="68" rx="8" '
        f'fill="{theme["box_accent"]}" stroke="{theme["box_accent_border"]}"/>'
    )
    lines.append(
        f'  <text x="{lx0 + 12:.1f}" y="{cy_box + 20:.1f}" class="sans" font-size="11.5" '
        f'font-weight="700" fill="{theme["ink"]}">Rule of thumb</text>'
    )
    lines.append(
        f'  <text x="{lx0 + 12:.1f}" y="{cy_box + 39:.1f}" class="mono" font-size="10.5" '
        f'fill="{theme["ink_muted"]}">-s 16M  → 64-core sweeps</text>'
    )
    lines.append(
        f'  <text x="{lx0 + 12:.1f}" y="{cy_box + 56:.1f}" class="mono" font-size="10.5" '
        f'fill="{theme["ink_muted"]}">-s 256M → archival store</text>'
    )

    lines.append(
        f'  <text x="32" y="{h - 14}" class="sans" font-size="11" fill="{theme["ink_subtle"]}">'
        f"Default CLI frame size is 16 MiB (max 512 MiB) · 1T pipe decode remains 896–2,404 MiB/s across all points</text>"
    )
    return svg_close(lines)


def render_architecture(theme: dict[str, str]) -> str:
    """Minimalist 4-stage pipeline diagram for README and docs/ARCHITECTURE.md."""
    w, h = 920, 224
    lines = svg_open(
        w,
        h,
        "tracezl compression and streaming architecture pipeline",
        theme,
    )

    lines.append(
        f'  <text x="28" y="34" class="sans" font-size="15.5" font-weight="700" '
        f'fill="{theme["ink"]}">tracezl Pipeline: Microarchitecture Prediction → OpenZL 0.3.0 → TZL1 Container</text>'
    )

    boxes = [
        (
            28,
            56,
            162,
            134,
            False,
            "1. Input Trace",
            "64 B / instruction",
            ["ip (u64)", "is_branch / taken", "2 dst + 4 src regs", "2 dst + 4 src mem"],
        ),
        (
            218,
            56,
            214,
            134,
            True,
            "2. !tracezl.fused",
            "Codec ID 204 · per-frame",
            ["2-way 16K PC cache", "BTB + fallthrough + RAS", "2-bit stride + RSP", "Tournament branch pred."],
        ),
        (
            460,
            56,
            214,
            134,
            True,
            "3. OpenZL 0.3.0",
            "6 typed streams · fmt v27",
            ["fast: Numeric + Zstd L6", "default: 2.6 KiB ACE", "max: 9-way + SparseNum", "train: custom ACE model"],
        ),
        (
            702,
            56,
            190,
            134,
            False,
            "4. TZL1 Container",
            "Self-contained · lossless",
            ["Header + Frame XXH32", "Stream XXH64 integrity", "SEEK_INDEX fast-forward", "1T pipe → ChampSim"],
        ),
    ]

    for bx, by, bw, bh, accent, title, sub, items in boxes:
        fill = theme["box_accent"] if accent else theme["box_fill"]
        stroke = theme["box_accent_border"] if accent else theme["card_border"]
        lines.append(
            f'  <rect x="{bx}" y="{by}" width="{bw}" height="{bh}" rx="9" '
            f'fill="{fill}" stroke="{stroke}" stroke-width="1.4"/>'
        )
        lines.append(
            f'  <text x="{bx + 14}" y="{by + 24}" class="sans" font-size="13" '
            f'font-weight="700" fill="{theme["ink"]}">{esc(title)}</text>'
        )
        lines.append(
            f'  <text x="{bx + 14}" y="{by + 41}" class="mono" font-size="10.5" '
            f'fill="{theme["ink_subtle"]}">{esc(sub)}</text>'
        )
        lines.append(
            f'  <line x1="{bx + 12}" y1="{by + 51}" x2="{bx + bw - 12}" y2="{by + 51}" '
            f'stroke="{theme["grid"]}" stroke-width="1"/>'
        )
        for i, item in enumerate(items):
            lines.append(
                f'  <text x="{bx + 14}" y="{by + 70 + i * 17}" class="sans" font-size="11.5" '
                f'fill="{theme["ink_muted"]}">· {esc(item)}</text>'
            )

    # Arrows between boxes
    for x1, x2 in [(190, 218), (432, 460), (674, 702)]:
        ym = 123
        lines.append(
            f'  <line x1="{x1 + 3}" y1="{ym}" x2="{x2 - 8}" y2="{ym}" '
            f'stroke="{theme["arrow"]}" stroke-width="1.8"/>'
        )
        lines.append(
            f'  <polygon points="{x2 - 2},{ym} {x2 - 9},{ym - 4.5} {x2 - 9},{ym + 4.5}" '
            f'fill="{theme["arrow"]}"/>'
        )

    lines.append(
        f'  <text x="28" y="{h - 12}" class="sans" font-size="11" fill="{theme["ink_subtle"]}">'
        f"Zero sidecar configs required · Byte-exact round-trip for every 64*N-byte trace</text>"
    )
    return svg_close(lines)


def generate_all(data: dict[str, Any]) -> dict[Path, str]:
    outputs: dict[Path, str] = {}
    for mode, theme in THEMES.items():
        outputs[ASSETS_DIR / f"hero_16m_bpi-{mode}.svg"] = render_hero_16m_bpi(data, theme)
        outputs[ASSETS_DIR / f"tradeoff_16m-{mode}.svg"] = render_tradeoff_16m(data, theme)
        outputs[ASSETS_DIR / f"full_traces_dpc3-{mode}.svg"] = render_full_traces(data, theme)
        outputs[ASSETS_DIR / f"framesize_scaling-{mode}.svg"] = render_framesize_scaling(data, theme)
        outputs[ASSETS_DIR / f"architecture-{mode}.svg"] = render_architecture(theme)
    return outputs


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate tracezl benchmark SVG charts.")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify committed SVG assets match bench/results/benchmarks.json without writing.",
    )
    args = parser.parse_args()

    data = json.loads(DATA_PATH.read_text(encoding="utf-8"))
    outputs = generate_all(data)

    if args.check:
        stale: list[str] = []
        for path, expected in outputs.items():
            if not path.exists() or path.read_text(encoding="utf-8") != expected:
                stale.append(str(path.relative_to(ROOT)))
        if stale:
            print("Stale SVG assets detected (run `python3 bench/plot.py`):", file=sys.stderr)
            for s in stale:
                print(f"  - {s}", file=sys.stderr)
            return 1
        print(f"All {len(outputs)} SVG assets are up to date.")
        return 0

    ASSETS_DIR.mkdir(parents=True, exist_ok=True)
    for path, content in outputs.items():
        path.write_text(content, encoding="utf-8")
    print(f"Generated {len(outputs)} SVG charts in {ASSETS_DIR.relative_to(ROOT)}/")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
