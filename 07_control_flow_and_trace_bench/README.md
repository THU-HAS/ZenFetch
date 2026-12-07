# Exp 7: Rejection-Loop & Workload-Trace Benchmarks

Evaluates cross-process Invalidate+Probe on a proof-of-concept rejection-sampling loop and a 6-class workload-trace classifier, with and without the `k = 3` sanitizer.

## Build and Run

```bash
make run CORE=8
```

## Verifying Results

Inspect `results/summary.json`, `results/rejection_loop.pdf`, and `results/trace_confusion.pdf`:

- **Rejection loop (400 iters):** `k = 0` achieves `~99–100%` accuracy (`AUC ~1.00`); `k = 3` drops to `~50%` balanced accuracy (`AUC ~0.50`).
- **6-class trace CV:** `k = 0` achieves `100%`; `k = 3` drops to `16.7%` (random chance).
