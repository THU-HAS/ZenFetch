#!/usr/bin/env python3
"""
Experiment 1 driver: Cross-Page Stride Prefetcher Detection & Multi-Line Sweep.
Characterizes the training threshold (TR=4), stride trigger curves, and multi-line scaling.
"""

import argparse
import csv
import json
import os
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def fmt_cmd(cmd):
    cwd = os.getcwd()
    out = []
    for i, tok in enumerate(cmd):
        s = str(tok)
        if os.path.isabs(s) and (s == cwd or s.startswith(cwd + os.sep)):
            rel = os.path.relpath(s, cwd)
            if (i == 0 or cmd[i - 1] in ("sudo", "-n")) and not rel.startswith("."):
                rel = "./" + rel
            out.append(rel)
        else:
            out.append(s)
    return shlex.join(out)


def run_cmd(cmd):
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    return res.stdout, res.stderr


def parse_csv(text):
    rows = list(csv.DictReader(text.strip().splitlines()))
    return [{k: int(v) for k, v in r.items()} for r in rows]


def _apply_paper_style(plt):
    plt.rcParams["font.family"] = "serif"
    plt.rcParams["font.serif"] = [
        "Linux Libertine", "Libertinus Serif", "Liberation Serif", "Nimbus Roman", "DejaVu Serif"
    ]
    plt.rcParams["font.size"] = 10.5
    plt.rcParams["axes.linewidth"] = 0.8


def plot_trigger_curve(curve_s1, curve_s3, out_dir):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("[WARN] matplotlib not installed; skipping trigger curve plot.")
        return

    _apply_paper_style(plt)
    fig, axs = plt.subplots(2, 1, layout="constrained", figsize=(8.0, 4.2))
    for ax, rows, xlabel, step_tick in [
        (axs[0], curve_s1, "probe (train_step: 8, stride: 1)", 4),
        (axs[1], curve_s3, "probe (train_step: 8, stride: 3)", 3),
    ]:
        xs = [r["page"] for r in rows]
        ys = [r["median_cycles"] for r in rows]
        tx = [r["page"] for r in rows if r["is_train"]]
        ty = [r["median_cycles"] for r in rows if r["is_train"]]
        px = [r["page"] for r in rows if r["prefetched"]]
        py = [r["median_cycles"] for r in rows if r["prefetched"]]
        ax.plot(xs, ys, color="#1f77b4", linewidth=1.4, label="Flush cache before triggering")
        ax.plot(tx, ty, "ro", markersize=4.5, label="Training Point", zorder=4)
        ax.plot(px, py, "g*", markersize=8.5, label="Prefetched Point", zorder=5)
        ax.set_xlabel(xlabel)
        ax.set_ylabel("Access Time (cycles)")
        if xs:
            ax.set_xticks(list(range(0, max(xs) + 1, step_tick)))
        ymax = max(ys) if ys else 600
        ax.set_ylim(-10, max(600, int((ymax + 80) // 100 * 100)))
        ax.grid(True, alpha=0.55)

    axs[0].legend(loc="lower center", bbox_to_anchor=(0.5, 1.04), ncol=3, frameon=True, fontsize=9.5)
    fig.savefig(out_dir / "prefetcher_trigger.pdf", bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_dir / "prefetcher_trigger.png", dpi=200, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def plot_multiline_sweep(sweep_rows, out_dir):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        import numpy as np
    except ImportError:
        print("[WARN] matplotlib/numpy not installed; skipping multi-line sweep heatmap.")
        return

    _apply_paper_style(plt)
    t_vals = sorted({r["train_step"] for r in sweep_rows})
    s_vals = sorted({r["stride"] for r in sweep_rows})
    grid = np.zeros((len(t_vals), len(s_vals)), dtype=int)
    for r in sweep_rows:
        grid[t_vals.index(r["train_step"]), s_vals.index(r["stride"])] = r["prefetched_count"]

    fig, ax = plt.subplots(figsize=(7.2, 4.6))
    im = ax.imshow(grid, cmap="Purples", interpolation="nearest", aspect="auto")
    ax.set_xticks(range(len(s_vals)))
    ax.set_xticklabels(s_vals)
    ax.set_yticks(range(len(t_vals)))
    ax.set_yticklabels(t_vals)
    ax.set_xlabel("Stride S (4 KB pages)")
    ax.set_ylabel("Training Step T")
    ax.grid(False)
    vmax = max(int(grid.max()), 1)
    for i in range(len(t_vals)):
        for j in range(len(s_vals)):
            val = grid[i, j]
            color = "white" if val > vmax * 0.55 else "black"
            ax.text(j, i, str(val), ha="center", va="center", color=color, fontsize=9)
    fig.colorbar(im, ax=ax, label="Prefetched Cache Lines")
    fig.tight_layout()
    fig.savefig(out_dir / "multiline_sweep.pdf", bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_dir / "multiline_sweep.png", dpi=200, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def main():
    ap = argparse.ArgumentParser(description="ZenFetch Exp 1: Prefetcher Trigger & Multi-Line Sweep")
    ap.add_argument("-c", "--core", type=int, default=0, help="CPU core to pin (default: 0)")
    ap.add_argument("-o", "--out", type=Path, default=HERE / "results", help="Output directory")
    ap.add_argument("--tmax", type=int, default=14, help="Max train_step for multi-line sweep (default: 14)")
    ap.add_argument("--smax", type=int, default=10, help="Max stride for multi-line sweep (default: 10)")
    ap.add_argument("--reps", type=int, default=5, help="Repetitions per probe point (default: 5)")
    args = ap.parse_args()

    binary = HERE / "build" / "prefetcher_trigger"
    if not binary.exists():
        build_cmd = ["make", "-C", str(HERE), "all"]
        print(f"[CMD] {fmt_cmd(build_cmd)}", flush=True)
        subprocess.run(build_cmd, check=True)

    args.out.mkdir(parents=True, exist_ok=True)

    print(f"[Exp 1] Running trigger curve (T=8, S=1) on core {args.core}...")
    out_s1, err_s1 = run_cmd([str(binary), "-c", str(args.core), "-m", "curve",
                              "-t", "8", "-s", "1", "-p", "25", "-r", str(args.reps)])
    (args.out / "trigger_s1.csv").write_text(out_s1)
    curve_s1 = parse_csv(out_s1)

    print(f"[Exp 1] Running trigger curve (T=8, S=3) on core {args.core}...")
    out_s3, err_s3 = run_cmd([str(binary), "-c", str(args.core), "-m", "curve",
                              "-t", "8", "-s", "3", "-p", "46", "-r", str(args.reps)])
    (args.out / "trigger_s3.csv").write_text(out_s3)
    curve_s3 = parse_csv(out_s3)

    print(f"[Exp 1] Running multi-line sweep (T=1..{args.tmax}, S=1..{args.smax}) on core {args.core}...")
    out_sw, err_sw = run_cmd([str(binary), "-c", str(args.core), "-m", "sweep",
                              "-t", str(args.tmax), "-s", str(args.smax), "-r", str(args.reps)])
    (args.out / "multiline_sweep.csv").write_text(out_sw)
    sweep_rows = parse_csv(out_sw)

    # Determine training threshold TR (smallest T with median prefetched_count > 0 across strides)
    by_t = {}
    for r in sweep_rows:
        by_t.setdefault(r["train_step"], []).append(r["prefetched_count"])
    tr_detected = None
    for t in sorted(by_t):
        if sum(1 for v in by_t[t] if v > 0) >= len(by_t[t]) // 2 + 1:
            tr_detected = t
            break

    pref_s1 = [r["page"] for r in curve_s1 if r["prefetched"]]
    pref_s3 = [r["page"] for r in curve_s3 if r["prefetched"]]

    summary = {
        "experiment": "01_prefetcher_trigger",
        "core": args.core,
        "calibration_stderr": err_s1.strip(),
        "training_threshold_TR": tr_detected,
        "expected_TR": 4,
        "curve_s1_prefetched_pages": pref_s1,
        "curve_s1_prefetched_count": len(pref_s1),
        "curve_s3_prefetched_pages": pref_s3,
        "curve_s3_prefetched_count": len(pref_s3),
        "multiline_by_T": {str(t): by_t[t] for t in sorted(by_t)},
        "passed": (tr_detected == 4 and len(pref_s1) >= 2 and len(pref_s3) >= 4),
    }
    (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")

    plot_trigger_curve(curve_s1, curve_s3, args.out)
    plot_multiline_sweep(sweep_rows, args.out)

    print("\n=== Experiment 1 Summary ===")
    print(f"  Detected Training Threshold (TR) : {tr_detected} (expected: 4)")
    print(f"  Trigger curve (T=8, S=1)         : {len(pref_s1)} lines -> pages {pref_s1}")
    print(f"  Trigger curve (T=8, S=3)         : {len(pref_s3)} lines -> pages {pref_s3}")
    print("  Multi-line matrix (rows=T, cols=S=1..{}):".format(args.smax))
    for t in sorted(by_t):
        vals = " ".join(f"{v:2d}" for v in by_t[t])
        print(f"    T={t:2d}: {vals}")
    print(f"  PASS: {summary['passed']}")
    print(f"  Outputs saved to: {args.out}")
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
