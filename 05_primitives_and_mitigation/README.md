# Exp 5: PageSweep, Invalidate+Probe & Sanitizer

Implements blind 4 KB collision search (**PageSweep**), cross-process **Invalidate+Probe**, and the software context-switch sanitizer.

## Build and Run

```bash
make run CORE=8
```

## Verifying Results

Inspect `results/summary.json`, `results/invalidate_probe.pdf`, and `results/sanitizer_mitigation.pdf`:

- **PageSweep:** locates the colliding offset in `3/3` trials (~2–40 ms/trial).
- **Alternating trace:** recovers the 32-step cross-process alternating bit pattern at `~97–100%` accuracy.
- **Sanitizer:** accuracy stays `~98–100%` for `k = 0, 1, 2` and drops to `~50%` at `k = 3, 4` (target set) and `k = 96` (all 32 sets).
