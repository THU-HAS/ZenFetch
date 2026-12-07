#!/usr/bin/env python3
"""
Experiment 8: Compiled-C Cache-Line-Oblivious `if/else` Branch Observation
              & Branchless `cmov` Mitigation PoC
"""

import argparse
import csv
import json
import os
import shlex
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
RESULTS_DIR = os.path.join(SCRIPT_DIR, "results")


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


def build():
    cmd = ["make", "-C", SCRIPT_DIR, "all"]
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    subprocess.run(cmd, check=True)


def parse_output(text):
    cal = {}
    fr = {}
    sweep = {}
    probes = {}
    for line in text.splitlines():
        parts = line.strip().split(",")
        if not parts:
            continue
        tag = parts[0]
        if tag == "CALIBRATION":
            for kv in parts[1:]:
                k, v = kv.split("=")
                cal[k] = int(v)
        elif tag == "FLUSH_RELOAD_BASELINE":
            for kv in parts[1:]:
                k, v = kv.split("=")
                if "/" in v:
                    h, t = v.split("/")
                    fr[k] = {"hits": int(h), "total": int(t)}
                elif k == "accuracy":
                    fr[k] = float(v)
                else:
                    fr[k] = int(v)
        elif tag == "BRANCH_PAGESWEEP":
            for kv in parts[1:]:
                k, v = kv.split("=")
                if k == "found_off":
                    sweep[k] = int(v, 16)
                elif k == "elapsed_ms":
                    sweep[k] = float(v)
                else:
                    sweep[k] = int(v)
        elif tag == "IF_PROBE":
            rec = {}
            mode = None
            for kv in parts[1:]:
                k, v = kv.split("=")
                if k == "mode":
                    mode = v
                elif "/" in v:
                    h, t = v.split("/")
                    rec[k] = {"hits": int(h), "total": int(t)}
                elif k == "accuracy":
                    rec[k] = float(v)
                else:
                    rec[k] = int(v)
            probes[mode] = rec
    return cal, fr, sweep, probes


def _apply_paper_style(plt):
    plt.rcParams["font.family"] = "serif"
    plt.rcParams["font.serif"] = [
        "Linux Libertine", "Libertinus Serif", "Liberation Serif", "Nimbus Roman", "DejaVu Serif"
    ]
    plt.rcParams["font.size"] = 10.5
    plt.rcParams["axes.linewidth"] = 0.8


def plot_results(csv_path, fr, probes, threshold, out_png, out_pdf):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        from matplotlib.patches import Patch
    except ImportError:
        print("[WARN] matplotlib not available; skipping plots.", file=sys.stderr)
        return

    _apply_paper_style(plt)
    rows_if = []
    with open(csv_path, "r") as f:
        for row in csv.DictReader(f):
            if row["mode"] == "if_else_branch":
                rows_if.append({
                    "idx": int(row["bit_idx"]),
                    "sel": int(row["selector"]),
                    "lat": int(row["probe_cycles"]),
                })

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(10.2, 3.4), gridspec_kw={"width_ratios": [0.95, 1.55]})

    # Left panel: Accuracy comparison (Flush+Reload vs ZenFetch if/else vs Branchless cmov)
    labels = ["Flush+Reload\n(Same Line)", "ZenFetch\n(if/else)", "ZenFetch +\ncmov"]
    accs = [
        fr.get("accuracy", 50.0),
        probes.get("if_else_branch", {}).get("accuracy", 0.0),
        probes.get("branchless_cmov", {}).get("accuracy", 50.0),
    ]
    colors = ["lightcoral", "#f0645a", "#3da5f4"]
    hatches = ["xx", "//", ""]
    bars = ax1.bar(range(3), accs, color=colors, width=0.52, edgecolor="black", linewidth=0.5, alpha=0.9)
    for b, h in zip(bars, hatches):
        b.set_hatch(h)
    ax1.axhline(50.0, color="gray", linestyle="--", linewidth=0.9, label="Random chance (50%)")
    for b, a in zip(bars, accs):
        ax1.text(b.get_x() + b.get_width() / 2, a + 2.5, f"{a:.1f}%",
                 ha="center", va="bottom", fontsize=8.8)
    ax1.set_xticks(range(3))
    ax1.set_xticklabels(labels, fontsize=8.8)
    ax1.set_ylabel("Recovery Accuracy (%)")
    ax1.set_xlabel("(a) Branch Probe vs. cmov")
    ax1.set_ylim(0, 128)
    ax1.grid(True, axis="y", linestyle="--", alpha=0.55)
    ax1.legend(loc="upper right", fontsize=8.2, framealpha=0.9)

    # Right panel: Per-bit probe timing trace (bars + line overlay + branch shading)
    sub = rows_if[:32]
    xs = [r["idx"] for r in sub]
    ys = [r["lat"] for r in sub]
    c_a, c_b = "#3da5f4", "#f0645a"
    b_cols = [c_a if r["sel"] == 0 else c_b for r in sub]
    b_hatches = ["" if r["sel"] == 0 else "//" for r in sub]
    bars2 = ax2.bar(xs, ys, color=b_cols, alpha=0.88, width=0.62, edgecolor="black", linewidth=0.45, zorder=3)
    for bar, h in zip(bars2, b_hatches):
        bar.set_hatch(h)
    ax2.plot(xs, ys, "o-", color="black", markersize=3.5, linewidth=1.0, alpha=0.75, zorder=4)
    for r in sub:
        ax2.axvspan(r["idx"] - 0.4, r["idx"] + 0.4,
                    color=(c_b if r["sel"] == 1 else c_a),
                    alpha=(0.14 if r["sel"] == 1 else 0.08), zorder=1)
    ax2.axhline(threshold, color="gray", linestyle="--", linewidth=0.9, alpha=0.75)
    ax2.set_xlabel("(b) Bit Index (first 32 of 64 random branch bits)")
    ax2.set_ylabel("Probe Timing (cycles)")
    ax2.set_ylim(0, max(ys + [650]) * 1.38)
    ax2.grid(True, alpha=0.35)
    legend_elements = [
        Patch(facecolor=c_a, hatch="", edgecolor="black", alpha=0.9, label="else branch (sel=0, hit)"),
        Patch(facecolor=c_b, hatch="//", edgecolor="black", alpha=0.9, label="if branch (sel=1, invalidated)"),
    ]
    ax2.legend(handles=legend_elements, loc="upper right", ncol=2, fontsize=8.0, framealpha=0.92)

    fig.tight_layout(pad=0.5)
    fig.savefig(out_png, dpi=200, bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_pdf, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description="ZenFetch Exp 8: Compiled if/else Branch Probe & cmov Mitigation")
    parser.add_argument("-c", "--core", type=int, default=8, help="Physical CPU core to pin (default: 8)")
    parser.add_argument("-n", "--bits", type=int, default=64, help="Random branch bits to test (default: 64)")
    args = parser.parse_args()

    os.makedirs(RESULTS_DIR, exist_ok=True)
    build()

    csv_path = os.path.join(RESULTS_DIR, "if_branch_trace.csv")
    print(f"[Exp 8] Running compiled if/else blind PageSweep, Invalidate+Probe & cmov mitigation on core {args.core}...")
    cmd = [os.path.join(SCRIPT_DIR, "build", "if_branch_probe"), "-c", str(args.core),
           "-n", str(args.bits), "-f", csv_path]
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    with open(os.path.join(RESULTS_DIR, "raw_output.txt"), "w") as f:
        f.write(res.stdout)

    cal, fr, sweep, probes = parse_output(res.stdout)

    fr_ok = abs(fr.get("accuracy", 0.0) - 50.0) <= 5.0
    if_ok = probes.get("if_else_branch", {}).get("accuracy", 0.0) >= 90.0
    cmov_ok = abs(probes.get("branchless_cmov", {}).get("accuracy", 0.0) - 50.0) <= 6.0
    passed = bool(fr_ok and if_ok and cmov_ok)

    summary = {
        "experiment": "08_primitive_pocs",
        "core": args.core,
        "bits": args.bits,
        "calibration": cal,
        "flush_reload_baseline": fr,
        "branch_pagesweep": sweep,
        "invalidate_probe": probes,
        "checks": {
            "flush_reload_oblivious_50pct": fr_ok,
            "compiled_if_branch_ge_90pct": if_ok,
            "branchless_cmov_mitigates_to_50pct": cmov_ok,
        },
        "passed": passed,
    }
    with open(os.path.join(RESULTS_DIR, "summary.json"), "w") as f:
        json.dump(summary, f, indent=2)

    plot_results(
        csv_path, fr, probes, cal.get("threshold", 240),
        os.path.join(RESULTS_DIR, "if_branch_poc.png"),
        os.path.join(RESULTS_DIR, "if_branch_poc.pdf"),
    )

    print("\n=== Experiment 8 Summary ===")
    print(f"  Flush+Reload baseline : {fr.get('accuracy', 0.0):6.2f}% "
          f"(sel0={fr['sel0_hits']['hits']}/{fr['sel0_hits']['total']}, "
          f"sel1={fr['sel1_hits']['hits']}/{fr['sel1_hits']['total']} — same 64B cache line)")
    print(f"  Blind PageSweep (.text): found_off=0x{sweep.get('found_off', 0):03x} "
          f"in {sweep.get('elapsed_ms', 0.0):.2f} ms ({sweep.get('offsets_tested', 0)} offsets)")
    p_if = probes["if_else_branch"]
    p_cm = probes["branchless_cmov"]
    print(f"  ZenFetch if/else      : {p_if['accuracy']:6.2f}% ({p_if['correct']}/{p_if['bits']}, "
          f"sel0_med={p_if['sel0_med']} cyc, sel1_med={p_if['sel1_med']} cyc)")
    print(f"  ZenFetch + cmov fix   : {p_cm['accuracy']:6.2f}% ({p_cm['correct']}/{p_cm['bits']}, "
          f"sel0_med={p_cm['sel0_med']} cyc, sel1_med={p_cm['sel1_med']} cyc)")
    print(f"  PASS: {passed}")
    print(f"  Outputs saved to: {RESULTS_DIR}")
    sys.exit(0 if passed else 1)


if __name__ == "__main__":
    main()
