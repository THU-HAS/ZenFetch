#!/usr/bin/env python3
"""
Experiment 6: TLB Residency, Destination Permissions, TLB Check Bypass & Speculative Trigger
"""

import argparse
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
    tlb_perm = {}
    spec_trig = {}
    for line in text.splitlines():
        parts = line.strip().split(",")
        if not parts:
            continue
        tag = parts[0]
        if tag == "CALIBRATION":
            for kv in parts[1:]:
                k, v = kv.split("=")
                cal[k] = int(v)
        elif tag in ("TLB_PERM", "SPEC_TRIG"):
            rec = {}
            mode = None
            for kv in parts[1:]:
                k, v = kv.split("=")
                if k == "mode":
                    mode = v
                elif k == "hits":
                    h, t = v.split("/")
                    rec["hits"] = int(h)
                    rec["trials"] = int(t)
                else:
                    rec[k] = int(v)
            if tag == "TLB_PERM":
                tlb_perm[mode] = rec
            else:
                spec_trig[mode] = rec
    return cal, tlb_perm, spec_trig


def _apply_paper_style(plt):
    plt.rcParams["font.family"] = "serif"
    plt.rcParams["font.serif"] = [
        "Linux Libertine", "Libertinus Serif", "Liberation Serif", "Nimbus Roman", "DejaVu Serif"
    ]
    plt.rcParams["font.size"] = 10.5
    plt.rcParams["axes.linewidth"] = 0.8


def plot_results(tlb_perm, spec_trig, out_png, out_pdf):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("[WARN] matplotlib not available; skipping plots.", file=sys.stderr)
        return

    _apply_paper_style(plt)
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(10.2, 3.4), gridspec_kw={"width_ratios": [1.0, 1.3]})

    tlb_order = ["Warm_DTLB_RW", "Cold_DTLB_RW", "Prot_None_Target"]
    tlb_labels = ["Warm DTLB\n(Dest RW)", "Cold DTLB\n(16 MiB thrash)", "Dest Page\n(PROT_NONE)"]
    tlb_rates = [100.0 * tlb_perm[m]["hits"] / max(1, tlb_perm[m]["trials"]) for m in tlb_order]
    tlb_meds = [tlb_perm[m]["median_cycles"] for m in tlb_order]
    tlb_cols = ["#1f77b4", "#ff7f0e", "lightcoral"]
    tlb_hatches = ["", "//", "xx"]

    bars1 = ax1.bar(range(3), tlb_rates, color=tlb_cols, width=0.52, edgecolor="black", linewidth=0.5, alpha=0.9)
    for b, h in zip(bars1, tlb_hatches):
        b.set_hatch(h)
    for b, r, med in zip(bars1, tlb_rates, tlb_meds):
        ax1.text(b.get_x() + b.get_width() / 2, r + 2.5, f"{r:.0f}%\n({med} cyc)",
                 ha="center", va="bottom", fontsize=8.3)
    ax1.set_xticks(range(3))
    ax1.set_xticklabels(tlb_labels, fontsize=8.6)
    ax1.set_ylabel("Prefetch Trigger Rate (%)")
    ax1.set_xlabel("(a) DTLB Walk & Destination Permissions")
    ax1.set_ylim(0, 126)
    ax1.grid(True, axis="y", linestyle="--", alpha=0.55)

    spec_order = ["Arch_Taken", "Spec_Mispred", "Spec_ProtNone_Bypass", "Spec_Fenced"]
    spec_labels = ["Architectural\n(Taken)", "Transient\n(RW Trigger)", "Transient\n(PROT_NONE Trig)", "Transient +\nLFENCE"]
    spec_rates = [100.0 * spec_trig[m]["hits"] / max(1, spec_trig[m]["trials"]) for m in spec_order]
    spec_meds = [spec_trig[m]["median_cycles"] for m in spec_order]
    spec_cols = ["#1f77b4", "#ff7f0e", "#2ca02c", "lightcoral"]
    spec_hatches = ["", "//", "..", "xx"]

    bars2 = ax2.bar(range(4), spec_rates, color=spec_cols, width=0.52, edgecolor="black", linewidth=0.5, alpha=0.9)
    for b, h in zip(bars2, spec_hatches):
        b.set_hatch(h)
    for b, r, med in zip(bars2, spec_rates, spec_meds):
        ax2.text(b.get_x() + b.get_width() / 2, r + 2.5, f"{r:.0f}%\n({med} cyc)",
                 ha="center", va="bottom", fontsize=8.3)
    ax2.set_xticks(range(4))
    ax2.set_xticklabels(spec_labels, fontsize=8.3)
    ax2.set_ylabel("Prefetch Trigger Rate (%)")
    ax2.set_xlabel("(b) Speculative Trigger & TLB Check Bypass")
    ax2.set_ylim(0, 126)
    ax2.grid(True, axis="y", linestyle="--", alpha=0.55)

    fig.tight_layout(pad=0.5)
    fig.savefig(out_png, dpi=200, bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_pdf, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description="ZenFetch Exp 6: TLB, Permissions & Speculative Trigger")
    parser.add_argument("-c", "--core", type=int, default=8, help="Physical CPU core to pin (default: 8)")
    parser.add_argument("-t", "--trials", type=int, default=25, help="Trials per condition (default: 25)")
    args = parser.parse_args()

    os.makedirs(RESULTS_DIR, exist_ok=True)
    build()

    print(f"[Exp 6] Running TLB, permission & speculative trigger characterization on core {args.core}...")
    cmd = [os.path.join(SCRIPT_DIR, "build", "tlb_transient_test"), "-c", str(args.core), "-t", str(args.trials)]
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    with open(os.path.join(RESULTS_DIR, "raw_output.txt"), "w") as f:
        f.write(res.stdout)

    cal, tlb_perm, spec_trig = parse_output(res.stdout)

    def rate(d, k):
        r = d.get(k, {"hits": 0, "trials": 1})
        return r["hits"] / max(1, r["trials"])

    warm_ok = rate(tlb_perm, "Warm_DTLB_RW") >= 0.85
    cold_ok = rate(tlb_perm, "Cold_DTLB_RW") >= 0.60
    prot_ok = rate(tlb_perm, "Prot_None_Target") <= 0.10
    arch_ok = rate(spec_trig, "Arch_Taken") >= 0.85
    spec_ok = rate(spec_trig, "Spec_Mispred") >= 0.60
    bypass_ok = rate(spec_trig, "Spec_ProtNone_Bypass") >= 0.60
    fence_ok = rate(spec_trig, "Spec_Fenced") <= 0.10

    passed = bool(warm_ok and cold_ok and prot_ok and arch_ok and spec_ok and bypass_ok and fence_ok)

    summary = {
        "experiment": "06_tlb_and_transient_char",
        "core": args.core,
        "trials": args.trials,
        "calibration": cal,
        "tlb_and_permissions": tlb_perm,
        "speculative_trigger": spec_trig,
        "checks": {
            "warm_dtlb_triggers": warm_ok,
            "cold_dtlb_ptw_triggers": cold_ok,
            "prot_none_dest_blocked": prot_ok,
            "arch_taken_triggers": arch_ok,
            "spec_mispred_triggers": spec_ok,
            "spec_protnone_trigger_bypass": bypass_ok,
            "spec_lfence_blocked": fence_ok,
        },
        "passed": passed,
    }
    with open(os.path.join(RESULTS_DIR, "summary.json"), "w") as f:
        json.dump(summary, f, indent=2)

    plot_results(
        tlb_perm, spec_trig,
        os.path.join(RESULTS_DIR, "tlb_speculation.png"),
        os.path.join(RESULTS_DIR, "tlb_speculation.pdf"),
    )

    print("\n=== Experiment 6 Summary ===")
    for m in ["Warm_DTLB_RW", "Cold_DTLB_RW", "Prot_None_Target"]:
        r = tlb_perm[m]
        print(f"  TLB/Perm {m:20s}: {r['hits']:2d}/{r['trials']} (median={r['median_cycles']} cyc)")
    for m in ["Arch_Taken", "Spec_Mispred", "Spec_ProtNone_Bypass", "Spec_Fenced"]:
        r = spec_trig[m]
        print(f"  SpecTrig {m:20s}: {r['hits']:2d}/{r['trials']} (median={r['median_cycles']} cyc)")
    print(f"  PASS: {passed}")
    print(f"  Outputs saved to: {RESULTS_DIR}")
    sys.exit(0 if passed else 1)


if __name__ == "__main__":
    main()
