# Exp 6: DTLB Walk, Page Permissions, TLB Check Bypass & Speculative Trigger

Tests prefetcher triggering across cold DTLB walks, destination-page `PROT_NONE` suppression, trigger-page `PROT_NONE` TLB check bypass under speculation, and speculatively executed loads.

## Build and Run

```bash
make run CORE=8
```

## Verifying Results

Inspect `results/summary.json` and `results/tlb_speculation.pdf`:

- **DTLB & destination permissions:** `Warm_DTLB_RW` and `Cold_DTLB_RW` trigger (`~22–25/25`); `Prot_None_Target` (prefetch destination page marked `PROT_NONE`) is suppressed (`0/25`).
- **Speculative trigger & TLB check bypass:** `Arch_Taken`, `Spec_Mispred`, and `Spec_ProtNone_Bypass` (triggering page marked `PROT_NONE`, destination RW) trigger (`~21–25/25`); `Spec_Fenced` (`LFENCE`) is blocked (`0/25`).
