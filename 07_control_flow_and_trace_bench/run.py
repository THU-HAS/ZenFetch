#!/usr/bin/env python3
"""
Experiment 7: Proof-of-Concept Control-Flow Distribution & Workload-Trace Classification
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

CLASS_NAMES = ["W0_Periodic", "W1_FrontBlk", "W2_BackBlk", "W3_TwinBurst", "W4_Center", "W5_3Pulse"]


def build():
    cmd = ["make", "-C", SCRIPT_DIR, "all"]
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    subprocess.run(cmd, check=True)


def parse_stdout(text):
    cal = {}
    blind = {}
    rej = {}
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
                blind[k] = int(v, 16)
        elif tag == "REJECTION_LOOP":
            rec = {}
            for kv in parts[1:]:
                k, v = kv.split("=")
                rec[k] = float(v) if k in ("precision", "recall", "accuracy") else int(v)
            rej[rec["san_k"]] = rec
    return cal, blind, rej


def compute_roc_auc(rows):
    """Exact Mann-Whitney U ROC-AUC for score = probe_cycles predicting is_accept=1."""
    pos = [r["probe_cycles"] for r in rows if r["is_accept"] == 1]
    neg = [r["probe_cycles"] for r in rows if r["is_accept"] == 0]
    if not pos or not neg:
        return 0.5
    wins = 0.0
    for p in pos:
        for n in neg:
            if p > n:
                wins += 1.0
            elif p == n:
                wins += 0.5
    return wins / (len(pos) * len(neg))


def evaluate_trace_classifier(fp_csv, san_k, threshold):
    """Stratified 5-fold cross-validation using nearest-centroid classifier on
    binarized/clipped probe latency traces (pure Python, no external ML libs)."""
    by_class = {c: [] for c in range(6)}
    with open(fp_csv, "r") as f:
        for row in csv.DictReader(f):
            if int(row["san_k"]) != san_k:
                continue
            cls = int(row["class_id"])
            vec = [1.0 if int(row[f"t{s:02d}"]) >= threshold else 0.0 for s in range(24)]
            by_class[cls].append(vec)

    n_folds = 5
    cm = [[0 for _ in range(6)] for _ in range(6)]
    total = 0
    correct = 0

    for fold in range(n_folds):
        # Compute per-class centroids on training split
        centroids = {}
        for c in range(6):
            train_vecs = [v for idx, v in enumerate(by_class[c]) if idx % n_folds != fold]
            dim = len(train_vecs[0])
            centroids[c] = [sum(v[d] for v in train_vecs) / len(train_vecs) for d in range(dim)]

        # Evaluate on validation fold
        for c in range(6):
            test_vecs = [v for idx, v in enumerate(by_class[c]) if idx % n_folds == fold]
            for v in test_vecs:
                best_c = min(
                    range(6),
                    key=lambda cc: sum((v[d] - centroids[cc][d]) ** 2 for d in range(len(v))),
                )
                cm[c][best_c] += 1
                total += 1
                if best_c == c:
                    correct += 1

    acc = 100.0 * correct / max(1, total)
    return acc, cm, total


def _apply_paper_style(plt):
    plt.rcParams["font.family"] = "serif"
    plt.rcParams["font.serif"] = [
        "Linux Libertine", "Libertinus Serif", "Liberation Serif", "Nimbus Roman", "DejaVu Serif"
    ]
    plt.rcParams["font.size"] = 10.5
    plt.rcParams["axes.linewidth"] = 0.8


def plot_rejection_loop(rej_csv, threshold, out_png, out_pdf):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("[WARN] matplotlib not available; skipping plots.", file=sys.stderr)
        return

    _apply_paper_style(plt)
    by_k = {0: [], 3: []}
    with open(rej_csv, "r") as f:
        for row in csv.DictReader(f):
            sk = int(row["san_k"])
            if sk in by_k:
                by_k[sk].append({
                    "iter": int(row["iter"]),
                    "is_accept": int(row["is_accept"]),
                    "probe_cycles": int(row["probe_cycles"]),
                })

    fig, axes = plt.subplots(1, 2, figsize=(9.4, 3.3), sharey=True)
    bins = [i * 25 for i in range(0, 36)]
    panels = [
        (0, "(a) Unmitigated (k = 0)"),
        (3, "(b) With Sanitizer (k = 3)"),
    ]
    for ax, (sk, xlabel_suffix) in zip(axes, panels):
        acc_lat = [min(r["probe_cycles"], 875) for r in by_k[sk] if r["is_accept"] == 1]
        rej_lat = [min(r["probe_cycles"], 875) for r in by_k[sk] if r["is_accept"] == 0]
        ax.hist(rej_lat, bins=bins, alpha=0.82, color="#3da5f4", edgecolor="black", linewidth=0.35,
                label="REJECT (no colliding load)")
        ax.hist(acc_lat, bins=bins, alpha=0.82, color="#f0645a", edgecolor="black", linewidth=0.35,
                hatch="//", label="ACCEPT (C2 invalidation)")
        ax.axvline(threshold, color="gray", linestyle="--", linewidth=0.9, label=f"Threshold ({threshold} cyc)")
        ax.set_xlabel(f"Probe Timing (cycles) — {xlabel_suffix}")
        ax.grid(True, axis="y", linestyle="--", alpha=0.5)
        ax.legend(loc="upper right", fontsize=8.2, framealpha=0.9)

    n_iters = len(by_k[0]) or len(by_k[3])
    axes[0].set_ylabel(f"Iteration Count (of {n_iters})")
    fig.tight_layout(pad=0.5)
    fig.savefig(out_png, dpi=200, bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_pdf, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def plot_confusion(cm0, acc0, cm3, acc3, out_png, out_pdf):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        return

    _apply_paper_style(plt)
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(9.8, 4.2))
    for ax, cm, cmap, xlabel in [
        (ax1, cm0, "Purples", f"Predicted Class — Unmitigated k=0 ({acc0:.1f}%)"),
        (ax2, cm3, "Reds", f"Predicted Class — Sanitized k=3 ({acc3:.1f}%)"),
    ]:
        norm = []
        for row in cm:
            s = max(1, sum(row))
            norm.append([100.0 * x / s for x in row])
        ax.imshow(norm, cmap=cmap, interpolation="nearest", vmin=0, vmax=100)
        ax.set_xticks(range(6))
        ax.set_yticks(range(6))
        ax.set_xticklabels(CLASS_NAMES, rotation=30, ha="right", fontsize=8.5)
        ax.set_yticklabels(CLASS_NAMES, fontsize=8.5)
        ax.set_xlabel(xlabel, fontsize=9.8)
        ax.grid(False)
        ax.set_aspect("equal")
        for i in range(6):
            for j in range(6):
                val = norm[i][j]
                ax.text(j, i, f"{val:.0f}", ha="center", va="center",
                        fontsize=8.8, color="white" if val >= 60 else "black")

    ax1.set_ylabel("True Class", fontsize=10)
    fig.tight_layout(pad=0.5)
    fig.savefig(out_png, dpi=200, bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_pdf, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description="ZenFetch Exp 7: Control-Flow & Trace Classification Benchmark")
    parser.add_argument("-c", "--core", type=int, default=8, help="Physical CPU core to pin (default: 8)")
    parser.add_argument("-r", "--rej-iters", type=int, default=400, help="Rejection-loop iterations (default: 400)")
    parser.add_argument("-t", "--traces-per-class", type=int, default=20, help="Traces per workload class (default: 20)")
    args = parser.parse_args()

    os.makedirs(RESULTS_DIR, exist_ok=True)
    build()

    rej_csv = os.path.join(RESULTS_DIR, "rejection_loop.csv")
    fp_csv = os.path.join(RESULTS_DIR, "workload_traces.csv")
    print(f"[Exp 7] Running proof-of-concept rejection-loop & 6-class workload-trace benchmark on core {args.core}...")
    cmd = [os.path.join(SCRIPT_DIR, "build", "cf_trace_bench"), "-c", str(args.core),
           "-r", str(args.rej_iters), "-t", str(args.traces_per_class),
           "-a", rej_csv, "-b", fp_csv]
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    with open(os.path.join(RESULTS_DIR, "raw_output.txt"), "w") as f:
        f.write(res.stdout)

    cal, blind, rej = parse_stdout(res.stdout)
    threshold = cal.get("threshold", 250)

    # Compute exact ROC-AUC for Part A
    rej_rows_by_k = {0: [], 3: []}
    with open(rej_csv, "r") as f:
        for row in csv.DictReader(f):
            sk = int(row["san_k"])
            if sk in rej_rows_by_k:
                rej_rows_by_k[sk].append({
                    "is_accept": int(row["is_accept"]),
                    "probe_cycles": int(row["probe_cycles"]),
                })
    auc0 = compute_roc_auc(rej_rows_by_k[0])
    auc3 = compute_roc_auc(rej_rows_by_k[3])

    def bal_acc(r):
        tpr = r["tp"] / max(1, r["tp"] + r["fn"])
        tnr = r["tn"] / max(1, r["tn"] + r["fp"])
        return round(50.0 * (tpr + tnr), 2)

    bal0 = bal_acc(rej[0])
    bal3 = bal_acc(rej[3])

    # Run 5-fold cross-validation for Part B
    acc0, cm0, total_tr = evaluate_trace_classifier(fp_csv, 0, threshold)
    acc3, cm3, _ = evaluate_trace_classifier(fp_csv, 3, threshold)

    rej_unmit_ok = (rej[0]["accuracy"] >= 90.0 and auc0 >= 0.90)
    rej_san_ok = (abs(auc3 - 0.5) <= 0.10 and abs(bal3 - 50.0) <= 5.0)
    fp_unmit_ok = (acc0 >= 90.0)
    fp_san_ok = (acc3 <= 30.0) # random chance over 6 classes = 16.7%

    passed = bool(rej_unmit_ok and rej_san_ok and fp_unmit_ok and fp_san_ok)

    summary = {
        "experiment": "07_control_flow_and_trace_bench",
        "core": args.core,
        "calibration": cal,
        "blind_collision": blind,
        "part_a_rejection_loop": {
            "unmitigated_k0": {**rej[0], "balanced_accuracy": bal0, "roc_auc": round(auc0, 4)},
            "sanitized_k3": {**rej[3], "balanced_accuracy": bal3, "roc_auc": round(auc3, 4)},
        },
        "part_b_workload_classification": {
            "classes": CLASS_NAMES,
            "total_traces": total_tr,
            "unmitigated_k0": {"cv5_accuracy_pct": round(acc0, 2), "confusion_matrix": cm0},
            "sanitized_k3": {"cv5_accuracy_pct": round(acc3, 2), "confusion_matrix": cm3},
        },
        "checks": {
            "rejection_loop_unmitigated_separable": rej_unmit_ok,
            "rejection_loop_sanitized_collapsed": rej_san_ok,
            "workload_fp_unmitigated_ge_90pct": fp_unmit_ok,
            "workload_fp_sanitized_near_chance": fp_san_ok,
        },
        "passed": passed,
    }
    with open(os.path.join(RESULTS_DIR, "summary.json"), "w") as f:
        json.dump(summary, f, indent=2)

    plot_rejection_loop(
        rej_csv, threshold,
        os.path.join(RESULTS_DIR, "rejection_loop.png"),
        os.path.join(RESULTS_DIR, "rejection_loop.pdf"),
    )
    plot_confusion(
        cm0, acc0, cm3, acc3,
        os.path.join(RESULTS_DIR, "trace_confusion.png"),
        os.path.join(RESULTS_DIR, "trace_confusion.pdf"),
    )

    print("\n=== Experiment 7 Summary ===")
    print(f"  7A Rejection Loop (k=0) : acc={rej[0]['accuracy']:6.2f}% bal_acc={bal0:6.2f}% "
          f"prec={rej[0]['precision']:6.2f}% rec={rej[0]['recall']:6.2f}% AUC={auc0:.4f}")
    print(f"  7A Rejection Loop (k=3) : bal_acc={bal3:6.2f}% AUC={auc3:.4f} (raw_acc={rej[3]['accuracy']:.1f}% = accept prior)")
    print(f"  7B 6-Class Trace  (k=0) : 5-fold CV accuracy = {acc0:6.2f}% ({total_tr} traces)")
    print(f"  7B 6-Class Trace  (k=3) : 5-fold CV accuracy = {acc3:6.2f}% (random chance = 16.7%)")
    print(f"  PASS: {passed}")
    print(f"  Outputs saved to: {RESULTS_DIR}")
    sys.exit(0 if passed else 1)


if __name__ == "__main__":
    main()
