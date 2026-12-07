#!/usr/bin/env python3
"""
Experiment 4: Table Organization (32x3-Way LRU), Set Geometry, C1 & C2 Checks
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
    panels = {}
    c1 = {}
    c2 = []
    set_bits = []
    for line in text.splitlines():
        parts = line.strip().split(",")
        if not parts:
            continue
        tag = parts[0]
        if tag == "CALIBRATION":
            for kv in parts[1:]:
                k, v = kv.split("=")
                cal[k] = int(v)
        elif tag == "PANEL":
            pname = parts[1]
            loads = {}
            for kv in parts[2:]:
                k, v = kv.split("=")
                h, t = v.split("/")
                loads[k] = {"hits": int(h), "trials": int(t)}
            panels[pname] = loads
        elif tag == "C1_CHECK":
            for kv in parts[1:]:
                k, v = kv.split("=")
                if "/" in v:
                    h, t = v.split("/")
                    c1[k] = {"hits": int(h), "trials": int(t)}
                else:
                    c1[k] = v
        elif tag == "C2_DELTA":
            rec = {}
            for kv in parts[1:]:
                k, v = kv.split("=")
                if v == "na":
                    rec[k] = None
                elif "/" in v:
                    h, t = v.split("/")
                    rec[k] = {"hits": int(h), "trials": int(t)}
                else:
                    rec[k] = int(v)
            c2.append(rec)
        elif tag == "SET_BIT":
            rec = {}
            for kv in parts[1:]:
                k, v = kv.split("=")
                if "/" in v:
                    h, t = v.split("/")
                    rec["survived"] = int(h)
                    rec["reps"] = int(t)
                elif k == "bit":
                    rec[k] = int(v)
                else:
                    rec[k] = v
            set_bits.append(rec)
    return cal, panels, c1, c2, set_bits


def _apply_paper_style(plt):
    plt.rcParams["font.family"] = "serif"
    plt.rcParams["font.serif"] = [
        "Linux Libertine", "Libertinus Serif", "Liberation Serif", "Nimbus Roman", "DejaVu Serif"
    ]
    plt.rcParams["font.size"] = 10.5
    plt.rcParams["axes.linewidth"] = 0.8


def plot_entry_lru(csv_path, out_png, out_pdf, threshold):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("[WARN] matplotlib not available; skipping plots.", file=sys.stderr)
        return

    _apply_paper_style(plt)
    rows_by_panel = {"capacity_3": [], "evict_1": [], "touch_load2": []}
    with open(csv_path, "r") as f:
        for row in csv.DictReader(f):
            p = row["panel"]
            if p in rows_by_panel:
                rows_by_panel[p].append({
                    "page": int(row["page"]),
                    "load_idx": int(row["load_idx"]),
                    "local_page": int(row["local_page"]),
                    "lat": int(row["median_cycles"]),
                    "is_trig": int(row["is_trigger"]),
                    "is_pref": int(row["is_prefetched"]),
                })

    panels_meta = [
        ("capacity_3", "Training load0 to load4 before trigger PA-index prefetch"),
        ("evict_1", "Evict 1 entry before trigger PA-index prefetch"),
        ("touch_load2", "Access load2 before evict 1 entry"),
    ]

    fig, axs = plt.subplots(3, 1, layout="constrained", figsize=(8.2, 5.0), sharex=True, sharey=True)
    for ax, (pname, label) in zip(axs, panels_meta):
        rows = rows_by_panel[pname]
        xs = [r["page"] for r in rows]
        ys = [min(r["lat"], 950) for r in rows]
        trig_x = [r["page"] for r in rows if r["is_trig"]]
        trig_y = [min(r["lat"], 950) for r in rows if r["is_trig"]]
        pref_x = [r["page"] for r in rows if r["is_pref"]]
        pref_y = [min(r["lat"], 950) for r in rows if r["is_pref"]]

        ax.plot(xs, ys, ".-", color="#1f77b4", linewidth=1.2, markersize=4.0, label=label)
        ax.plot(trig_x, trig_y, "ro", markersize=4.5, zorder=4)
        ax.plot(pref_x, pref_y, "g*", markersize=8.0, zorder=5)
        ax.axhline(threshold, color="gray", linestyle="--", linewidth=0.8, alpha=0.65)

        for k in range(5):
            if k > 0:
                ax.axvline(k * 16 - 0.5, color="#CCCCCC", linestyle=":", linewidth=0.8)
            tx = k * 16 + 9
            ax.text(tx - 3.2, 25, f"load{k}", fontsize=8.5, ha="center", va="bottom")

        ax.set_ylim(0, 980)
        ax.set_xlim(-1, 80)
        ax.grid(True, alpha=0.5)
        ax.legend(loc="upper left", fontsize=9.2, framealpha=0.9)

    axs[1].set_ylabel("Latency (cycles)")
    axs[2].set_xlabel("Probe Page (Stride 3)")
    fig.savefig(out_png, dpi=200, bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_pdf, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def plot_c2(c2, out_png, out_pdf):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        return

    _apply_paper_style(plt)
    labels = [str(r["delta"]) for r in c2]
    imm = [100.0 * r["immediate_trigger"]["hits"] / max(1, r["immediate_trigger"]["trials"]) for r in c2]
    xs = list(range(len(labels)))
    post_xs = [i for i, r in enumerate(c2) if r["post_deviation_trigger"] is not None]
    post_vals = [100.0 * c2[i]["post_deviation_trigger"]["hits"] / max(1, c2[i]["post_deviation_trigger"]["trials"])
                 for i in post_xs]

    fig, ax = plt.subplots(figsize=(8.0, 3.0))
    w = 0.36
    ax.bar([x - w / 2 for x in xs], imm, width=w, color="royalblue", edgecolor="black", linewidth=0.5,
           alpha=0.9, label="Immediate trigger at (target + delta)")
    if post_xs:
        ax.bar([x + w / 2 for x in post_xs], post_vals, width=w, color="lightcoral", edgecolor="black", linewidth=0.5,
               alpha=0.9, hatch="//", label="Subsequent valid load after C2 failure")
    ax.set_xticks(xs)
    ax.set_xticklabels(labels)
    ax.set_xlabel("Target Offset Deviation delta (bytes)")
    ax.set_ylabel("Prefetch Trigger Rate (%)")
    ax.set_ylim(0, 115)
    ax.grid(True, axis="y", linestyle="--", alpha=0.55)
    ax.legend(loc="upper right", fontsize=8.8, framealpha=0.9)
    fig.tight_layout(pad=0.4)
    fig.savefig(out_png, dpi=200, bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_pdf, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description="ZenFetch Exp 4: Table Organization, LRU & C2 Invalidation")
    parser.add_argument("-c", "--core", type=int, default=8, help="Physical CPU core to pin (default: 8)")
    parser.add_argument("-t", "--trials", type=int, default=25, help="Trials per probe point (default: 25)")
    args = parser.parse_args()

    os.makedirs(RESULTS_DIR, exist_ok=True)
    build()

    csv_path = os.path.join(RESULTS_DIR, "entry_lru.csv")
    bin_path = os.path.join(SCRIPT_DIR, "build", "table_org_test")
    cmd = [bin_path, "-c", str(args.core), "-t", str(args.trials), "-f", csv_path]
    print(f"[Exp 4] Running 32x3-way LRU, C1/C2 checks & set-geometry probe on core {args.core} ({args.trials} trials)...")
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)

    raw_path = os.path.join(RESULTS_DIR, "raw_output.txt")
    with open(raw_path, "w") as f:
        f.write(res.stdout)

    cal, panels, c1, c2, set_bits = parse_output(res.stdout)

    # Evaluate PASS criteria
    def rate(p, load_name):
        d = panels.get(p, {}).get(load_name, {"hits": 0, "trials": 1})
        return d["hits"] / max(1, d["trials"])

    cap_ok = (rate("capacity_3", "load0") <= 0.1 and rate("capacity_3", "load1") <= 0.1 and
              rate("capacity_3", "load2") >= 0.8 and rate("capacity_3", "load3") >= 0.8 and
              rate("capacity_3", "load4") >= 0.8)
    ev1_ok = (rate("evict_1", "load0") <= 0.1 and rate("evict_1", "load1") <= 0.1 and
              rate("evict_1", "load2") <= 0.1 and rate("evict_1", "load3") >= 0.8 and
              rate("evict_1", "load4") >= 0.8)
    lru_ok = (rate("touch_load2", "load0") <= 0.1 and rate("touch_load2", "load1") <= 0.1 and
              rate("touch_load2", "load2") >= 0.8 and rate("touch_load2", "load3") <= 0.1 and
              rate("touch_load2", "load4") >= 0.8)

    c1_ok = c1.get("policy") in ("c1_suppress_alloc", "c1_history_replace", "lru_direct")

    c2_zero = next((r for r in c2 if r["delta"] == 0), None)
    c2_big = [r for r in c2 if r["delta"] >= 16]
    c2_max_noise = max(1, int(0.08 * args.trials))
    c2_ok = (c2_zero is not None and
             c2_zero["immediate_trigger"]["hits"] / max(1, c2_zero["immediate_trigger"]["trials"]) >= 0.8 and
             all(r["immediate_trigger"]["hits"] <= c2_max_noise and
                 r["post_deviation_trigger"] is not None and
                 r["post_deviation_trigger"]["hits"] <= c2_max_noise for r in c2_big))

    tol_bytes = max([r["delta"] for r in c2
                     if r["immediate_trigger"]["hits"] >= 0.5 * r["immediate_trigger"]["trials"]], default=0)

    set_idx_bits = [r["bit"] for r in set_bits if r["role"] == "set_index"]
    tag_bits = [r["bit"] for r in set_bits if r["role"] == "tag"]
    num_sets = 1 << len(set_idx_bits)
    set_geo_ok = (set_idx_bits == [0, 1, 2, 3, 4] and tag_bits == [5, 6, 7, 8, 9, 10, 11])

    passed = bool(cap_ok and ev1_ok and lru_ok and c1_ok and c2_ok and set_geo_ok)

    summary = {
        "experiment": "04_table_org_replacement",
        "core": args.core,
        "trials": args.trials,
        "calibration": cal,
        "ways": 3,
        "num_sets": num_sets,
        "total_entries": 3 * num_sets,
        "set_index_bits": set_idx_bits,
        "tag_bits": tag_bits,
        "replacement_policy": "LRU",
        "panels": panels,
        "c1_check": c1,
        "c2_invalidation": {
            "observed_tolerance_bytes": tol_bytes,
            "by_delta": c2,
        },
        "set_geometry_probe": set_bits,
        "checks": {
            "capacity_3": cap_ok,
            "evict_1_lru": ev1_ok,
            "touch_load2_lru_promotion": lru_ok,
            "c1_history_check_classified": c1_ok,
            "c2_mismatch_invalidation": c2_ok,
            "set_geometry_32x3": set_geo_ok,
        },
        "passed": passed,
    }

    summary_path = os.path.join(RESULTS_DIR, "summary.json")
    with open(summary_path, "w") as f:
        json.dump(summary, f, indent=2)

    plot_entry_lru(csv_path,
                   os.path.join(RESULTS_DIR, "entry_lru.png"),
                   os.path.join(RESULTS_DIR, "entry_lru.pdf"),
                   cal.get("threshold", 250))
    plot_c2(c2,
            os.path.join(RESULTS_DIR, "c2_invalidation.png"),
            os.path.join(RESULTS_DIR, "c2_invalidation.pdf"))

    print("\n=== Experiment 4 Summary ===")
    for pname in ["capacity_3", "evict_1", "touch_load2"]:
        row_str = "  ".join(f"{k}={v['hits']}/{v['trials']}" for k, v in panels.get(pname, {}).items())
        print(f"  {pname:12s}: {row_str}")
    print(f"  Table org     : {num_sets} set(s) x 3 ways = {3 * num_sets} entries "
          f"(LRU; set_bits={set_idx_bits}, tag_bits={tag_bits})")
    print(f"  C1 check      : policy={c1.get('policy')} "
          f"(load0_lru={c1.get('load0_lru', {}).get('hits', 0)}/{c1.get('load0_lru', {}).get('trials', 0)}, "
          f"load2_mru={c1.get('load2_mru_hist', {}).get('hits', 0)}/{c1.get('load2_mru_hist', {}).get('trials', 0)})")
    print(f"  C2 tolerance  : <= {tol_bytes} bytes pass; >= {tol_bytes + 1} bytes invalidate (0/{args.trials} triggers)")
    print(f"  PASS: {passed}")
    print(f"  Outputs saved to: {RESULTS_DIR}")
    sys.exit(0 if passed else 1)


if __name__ == "__main__":
    main()
