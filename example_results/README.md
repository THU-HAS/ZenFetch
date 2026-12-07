# Example Results

Reference outputs collected on three AMD EPYC processors:

- [`zen3/`](zen3/master_summary.json) — AMD EPYC 7543 (Zen 3)
- [`zen4/`](zen4/master_summary.json) — AMD EPYC 9554 (Zen 4)
- [`zen5/`](zen5/master_summary.json) — AMD EPYC 9255 (Zen 5)

## Summary

| Module | Zen 3 (`EPYC 7543`) | Zen 4 (`EPYC 9554`) | Zen 5 (`EPYC 9255`) |
| :--- | :--- | :--- | :--- |
| **01** (`TR` & Multi-Line) | `TR=4`; `S=1`: 4 lines; `S=3..10`: up to 15 | `TR=4`; `S=1`: 4 lines; `S=3..10`: `2,4,6,8–9,10–11,12–13,14` | `TR=4`; `S=1`: 6 lines; linear `T-2` (`S=1..10`) |
| **02** (Residency & SMT) | L1 `0/25`, L2–DRAM `25/25`; SMT `23/25` vs `0/25` | L1 `0/25`, L2 `24/25`, SMT1–DRAM `25/25`; SMT `25/25` vs `0/25` | L1 `0/25`, L2–DRAM `25/25`; SMT `25/25` vs `0/25` |
| **03** (VA/PA & IPA Hash) | CoW `27/0/29`; Step1 `1/1`, Step2 `9/9`, Step3 `1000/1000` | CoW `25/0/25`; Step1 `1/1` | CoW `30/0/30`; Step1 `1/1`, Step2 `9/9`, Step3 `1000/1000` |
| **04** (32×3 LRU, C1 & C2) | 3 panels `25/25`; `32×3=96` LRU; C1 `c1_suppress_alloc`; C2 `<=3B` / `>=4B` | 3 panels `25/25`; `32×3=96` LRU; C1 `c1_suppress_alloc`; C2 `<=3B` / `>=4B` | 3 panels `25/25`; `32×3=96` LRU; C1 `lru_direct`; C2 `<=7B` / `>=8B` |
| **05** (PageSweep, Probe & Sanitizer) | PS `3/3`; Trace `32/32`; `k=0..2`: `100%` → `k>=3`: `50%` | PS `3/3`; Trace `32/32`; `k=0..2`: `77–100%` → `k>=3`: `50–51%` | PS `3/3`; Trace `32/32`; `k=0..2`: `99–100%` → `k>=3`: `50%` |
| **06** (TLB, Perm, Bypass, Speculative) | Warm/Cold `25/25`, Dest `PROT_NONE` `0/25`; Arch `25/25`, Spec `24/25`, Bypass `23/25`, `LFENCE` `0/25` | Warm `25/25`, Cold `19/25`, Dest `PROT_NONE` `0/25`; Arch `25/25`, Spec `22/25`, Bypass `18/25`, `LFENCE` `0/25` | Warm/Cold `25/25`, Dest `PROT_NONE` `0/25`; Arch/Spec `25/25`, Bypass `23/25`, `LFENCE` `0/25` |
| **07** (Loop & Trace) | 7A `99.3%` → `50.0%`; 7B `100%` → `16.7%` | 7A `100.0%` → `50.2%`; 7B `100%` → `16.7%` | 7A `100.0%` → `50.0%`; 7B `100%` → `16.7%` |
| **08** (`.text` `if/else` & `cmov`) | FR `50%`; ZenFetch `95.3%`; `cmov` `50%` | FR `50%`; ZenFetch `100.0%`; `cmov` `50%` | FR `50%`; ZenFetch `100.0%`; `cmov` `50%` |
