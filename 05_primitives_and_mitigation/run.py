#!/usr/bin/env python3
"""
Experiment 5: PageSweep, Cross-Process Invalidate+Probe & Software Sanitizer Defense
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


def parse_pagesweep(text):
    cal = {}
    trials = []
    summary = {}
    for line in text.splitlines():
        parts = line.strip().split(",")
        if not parts:
            continue
        tag = parts[0]
        if tag == "CALIBRATION":
            for kv in parts[1:]:
                k, v = kv.split("=")
                cal[k] = int(v)
        elif tag == "PAGESWEEP_TRIAL":
            rec = {}
            for kv in parts[1:]:
                k, v = kv.split("=")
                if k in ("found_off", "pred_off"):
                    rec[k] = None if v == "none" else int(v, 16)
                elif k == "confirm_hits":
                    h, t = v.split("/")
                    rec["confirm_hits"] = int(h)
                    rec["confirm_reps"] = int(t)
                elif k == "elapsed_ms":
                    rec[k] = float(v)
                else:
                    rec[k] = int(v)
            trials.append(rec)
        elif tag == "PAGESWEEP_SUMMARY":
            for kv in parts[1:]:
                k, v = kv.split("=")
                summary[k] = float(v) if k == "avg_elapsed_ms" else int(v)
    return cal, trials, summary


def parse_state_probe(text):
    cal = {}
    blind = {}
    alt_trace = {}
    sanitizer = []
    for line in text.splitlines():
        parts = line.strip().split(",")
        if not parts:
            continue
        tag = parts[0]
        if tag == "CALIBRATION":
            for kv in parts[1:]:
                k, v = kv.split("=")
                cal[k] = int(v)
        elif tag == "BLIND_COLLISION":
            for kv in parts[1:]:
                k, v = kv.split("=")
                if k == "found_off":
                    blind[k] = int(v, 16)
                elif k == "elapsed_ms":
                    blind[k] = float(v)
                else:
                    blind[k] = int(v)
        elif tag in ("ALT_TRACE", "FIG9_TRACE"):
            for kv in parts[1:]:
                k, v = kv.split("=")
                alt_trace[k] = float(v) if k == "accuracy" else int(v)
        elif tag == "SANITIZER":
            rec = {}
            for kv in parts[1:]:
                k, v = kv.split("=")
                if k == "accuracy":
                    rec[k] = float(v)
                elif "/" in v:
                    h, t = v.split("/")
                    rec[k] = {"hits": int(h), "total": int(t)}
                else:
                    rec[k] = int(v)
            sanitizer.append(rec)
    return cal, blind, alt_trace, sanitizer


def _apply_paper_style(plt):
    plt.rcParams["font.family"] = "serif"
    plt.rcParams["font.serif"] = [
        "Linux Libertine", "Libertinus Serif", "Liberation Serif", "Nimbus Roman", "DejaVu Serif"
    ]
    plt.rcParams["font.size"] = 10.5
    plt.rcParams["axes.linewidth"] = 0.8


def plot_probe_and_sanitizer(trace_csv, sanitizer, threshold, out_probe_png, out_probe_pdf, out_san_png, out_san_pdf):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        from matplotlib.patches import Patch
    except ImportError:
        print("[WARN] matplotlib not available; skipping plots.", file=sys.stderr)
        return

    _apply_paper_style(plt)

    # Plot 1: Alternating bit trace
    steps, bits, cycles = [], [], []
    with open(trace_csv, "r") as f:
        for row in csv.DictReader(f):
            steps.append(int(row["step"]))
            bits.append(int(row["bit"]))
            cycles.append(int(row["probe_cycles"]))

    fig, ax = plt.subplots(figsize=(8.4, 2.5))
    ax.plot(steps, cycles, linestyle="--", color="#d62728", linewidth=1.5, zorder=3)
    ax.plot(steps, cycles, marker="o", linestyle="", color="#1f77b4", markersize=5.5, zorder=4)
    for s, b in zip(steps, bits):
        if b == 1:
            ax.axvspan(s - 0.35, s + 0.35, color="red", alpha=0.09, zorder=1)
        else:
            ax.axvspan(s - 0.35, s + 0.35, color="blue", alpha=0.07, zorder=1)
    ax.axhline(threshold, color="gray", linestyle="--", linewidth=0.9, alpha=0.7)
    ax.set_xticks(steps[::2] if len(steps) > 20 else steps)
    ax.set_xlabel("Step")
    ax.set_ylabel("Probe Timing (cycle)")
    ax.set_ylim(0, max(max(cycles) * 1.22, threshold * 1.8))
    ax.grid(True, alpha=0.5)
    legend_handles = [
        Patch(facecolor="#1f77b4", alpha=0.25, edgecolor="black", label="bit = 0 (hit)"),
        Patch(facecolor="#d62728", alpha=0.25, edgecolor="black", label="bit = 1 (invalidated)"),
    ]
    ax.legend(handles=legend_handles, loc="upper right", ncol=2, fontsize=8.5, framealpha=0.9)
    fig.tight_layout(pad=0.35)
    fig.savefig(out_probe_png, dpi=200, bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_probe_pdf, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)

    # Plot 2: Software Sanitizer accuracy & cycle overhead
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(9.4, 3.3))
    labels = [f"k={r['k']}" if r["k"] <= 4 else "k=96\n(all sets)" for r in sanitizer]
    accs = [r["accuracy"] for r in sanitizer]
    cycs = [r["san_med_cycles"] for r in sanitizer]
    xs = list(range(len(labels)))
    colors = ["lightcoral" if a > 65 else "royalblue" for a in accs]
    hatches = ["//" if a > 65 else "" for a in accs]

    bars = ax1.bar(xs, accs, color=colors, width=0.55, edgecolor="black", linewidth=0.5, alpha=0.9)
    for b, h in zip(bars, hatches):
        b.set_hatch(h)
    ax1.axhline(50.0, color="gray", linestyle="--", linewidth=0.9, label="Random chance (50%)")
    for b, a in zip(bars, accs):
        ax1.text(b.get_x() + b.get_width() / 2, a + 2.2, f"{a:.0f}%",
                 ha="center", va="bottom", fontsize=8.8)
    ax1.set_xticks(xs)
    ax1.set_xticklabels(labels, fontsize=8.8)
    ax1.set_ylabel("Decoding Accuracy (%)")
    ax1.set_xlabel("(a) Isolation vs. Sanitizer Loads")
    ax1.set_ylim(0, 122)
    ax1.grid(True, axis="y", linestyle="--", alpha=0.55)
    ax1.legend(loc="upper right", fontsize=8.5, framealpha=0.9)

    bars2 = ax2.bar(xs, cycs, color="royalblue", width=0.55, edgecolor="black", linewidth=0.5, alpha=0.9)
    for b, c in zip(bars2, cycs):
        ax2.text(b.get_x() + b.get_width() / 2, c + max(cycs) * 0.02, f"{c:,}",
                 ha="center", va="bottom", fontsize=8.2)
    ax2.set_xticks(xs)
    ax2.set_xticklabels(labels, fontsize=8.8)
    ax2.set_ylabel("Median Overhead (cycles)")
    ax2.set_xlabel("(b) Context-Switch Sanitizer Cost")
    ax2.set_ylim(0, max(cycs) * 1.18)
    ax2.grid(True, axis="y", linestyle="--", alpha=0.55)

    fig.tight_layout(pad=0.5)
    fig.savefig(out_san_png, dpi=200, bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_san_pdf, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description="ZenFetch Exp 5: PageSweep, Invalidate+Probe & Sanitizer")
    parser.add_argument("-c", "--core", type=int, default=8, help="Physical CPU core to pin (default: 8)")
    parser.add_argument("-t", "--sweep-trials", type=int, default=3, help="PageSweep trials (default: 3)")
    parser.add_argument("-n", "--bits", type=int, default=100, help="Balanced random bits per sanitizer k (default: 100)")
    args = parser.parse_args()

    os.makedirs(RESULTS_DIR, exist_ok=True)
    build()

    # Part 5A: PageSweep
    print(f"[Exp 5A] Running blind PageSweep ({args.sweep_trials} trials) on core {args.core}...")
    ps_cmd = [os.path.join(SCRIPT_DIR, "build", "pagesweep"), "-c", str(args.core), "-t", str(args.sweep_trials)]
    print(f"[CMD] {fmt_cmd(ps_cmd)}", flush=True)
    ps_res = subprocess.run(ps_cmd, capture_output=True, text=True, check=True)
    with open(os.path.join(RESULTS_DIR, "pagesweep.txt"), "w") as f:
        f.write(ps_res.stdout)
    ps_cal, ps_trials, ps_sum = parse_pagesweep(ps_res.stdout)

    # Part 5B: Cross-process Invalidate+Probe & Sanitizer
    trace_csv = os.path.join(RESULTS_DIR, "invalidate_probe_trace.csv")
    print(f"[Exp 5B] Running blind cross-process Invalidate+Probe & Sanitizer ({args.bits} bits/k) on core {args.core}...")
    sp_cmd = [os.path.join(SCRIPT_DIR, "build", "state_probe_sanitizer"), "-c", str(args.core),
              "-n", str(args.bits), "-f", trace_csv]
    print(f"[CMD] {fmt_cmd(sp_cmd)}", flush=True)
    sp_res = subprocess.run(sp_cmd, capture_output=True, text=True, check=True)
    with open(os.path.join(RESULTS_DIR, "state_probe_sanitizer.txt"), "w") as f:
        f.write(sp_res.stdout)
    sp_cal, blind, alt_trace, sanitizer = parse_state_probe(sp_res.stdout)

    # Evaluate PASS criteria
    ps_ok = (ps_sum.get("success", 0) == ps_sum.get("trials", -1) and ps_sum.get("trials", 0) > 0)
    k0 = next((r for r in sanitizer if r["k"] == 0), None)
    k1 = next((r for r in sanitizer if r["k"] == 1), None)
    k2 = next((r for r in sanitizer if r["k"] == 2), None)
    k3 = next((r for r in sanitizer if r["k"] == 3), None)
    k4 = next((r for r in sanitizer if r["k"] == 4), None)
    k96 = next((r for r in sanitizer if r["k"] == 96), None)

    alt_ok = alt_trace.get("accuracy", 0.0) >= 85.0
    k0_ok = (k0 is not None and k0["accuracy"] >= 90.0)
    k1_k2_ok = (k1 is not None and k1["accuracy"] >= 75.0 and
                k2 is not None and k2["accuracy"] >= 75.0)
    k3_ok = (k3 is not None and 44.0 <= k3["accuracy"] <= 56.0 and k3["bit0_hits"]["hits"] <= 3)
    k4_ok = (k4 is not None and 44.0 <= k4["accuracy"] <= 56.0 and k4["bit0_hits"]["hits"] <= 3)
    k96_ok = (k96 is not None and 44.0 <= k96["accuracy"] <= 56.0 and k96["bit0_hits"]["hits"] <= 3)

    passed = bool(ps_ok and alt_ok and k0_ok and k1_k2_ok and k3_ok and k4_ok and k96_ok)

    summary = {
        "experiment": "05_primitives_and_mitigation",
        "core": args.core,
        "pagesweep": {
            "calibration": ps_cal,
            "trials": ps_trials,
            "summary": ps_sum,
        },
        "cross_process_invalidate_probe": {
            "calibration": sp_cal,
            "blind_collision": blind,
            "alternating_trace": alt_trace,
            "sanitizer_eval": sanitizer,
        },
        "checks": {
            "pagesweep_all_trials_found": ps_ok,
            "alternating_trace_ge_85pct": alt_ok,
            "cross_process_k0_ge_90pct": k0_ok,
            "sanitizer_k1_k2_remain_ge_75pct": k1_k2_ok,
            "sanitizer_k3_isolates_to_50pct": k3_ok,
            "sanitizer_k4_isolates_to_50pct": k4_ok,
            "sanitizer_k96_blind_allsets_isolates_to_50pct": k96_ok,
        },
        "passed": passed,
    }

    with open(os.path.join(RESULTS_DIR, "summary.json"), "w") as f:
        json.dump(summary, f, indent=2)

    plot_probe_and_sanitizer(
        trace_csv, sanitizer, sp_cal.get("threshold", 250),
        os.path.join(RESULTS_DIR, "invalidate_probe.png"),
        os.path.join(RESULTS_DIR, "invalidate_probe.pdf"),
        os.path.join(RESULTS_DIR, "sanitizer_mitigation.png"),
        os.path.join(RESULTS_DIR, "sanitizer_mitigation.pdf"),
    )

    print("\n=== Experiment 5 Summary ===")
    print(f"  5A PageSweep          : {ps_sum.get('success', 0)}/{ps_sum.get('trials', 0)} trials found, "
          f"avg={ps_sum.get('avg_elapsed_ms', 0.0):.2f} ms")
    print(f"  5B Blind Cross-Proc   : found_off=0x{blind.get('found_off', 0):03x} in "
          f"{blind.get('elapsed_ms', 0.0):.2f} ms ({blind.get('offsets_tested', 0)} offsets)")
    print(f"  5B Alt Trace (k=0)    : {alt_trace.get('correct', 0)}/{alt_trace.get('steps', 0)} ({alt_trace.get('accuracy', 0.0):.2f}%)")
    for r in sanitizer:
        tag = f"k={r['k']:2d}" + (" (all 32 sets)" if r["k"] == 96 else " (target set) ")
        print(f"  5B Sanitizer {tag}: acc={r['accuracy']:6.2f}% "
              f"(b0={r['bit0_hits']['hits']}/{r['bit0_hits']['total']} med={r['bit0_med']} cyc, "
              f"b1={r['bit1_hits']['hits']}/{r['bit1_hits']['total']} med={r['bit1_med']} cyc, "
              f"san={r['san_med_cycles']:,} cyc)")
    print(f"  PASS: {passed}")
    print(f"  Outputs saved to: {RESULTS_DIR}")
    sys.exit(0 if passed else 1)


if __name__ == "__main__":
    main()
