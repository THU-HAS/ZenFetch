# Exp 1: Prefetcher Trigger & Multi-Line Sweep

Characterizes the cross-page stride prefetcher trigger threshold (`TR = 4`) and multi-line prefetch scaling across training step `T` and page stride `S`.

## Build and Run

```bash
make run CORE=8
```

## Verifying Results

Inspect `results/summary.json`, `results/prefetcher_trigger.pdf`, and `results/multiline_sweep.pdf`:

- `training_threshold_TR == 4` (`T = 1..3` prefetch `0` lines; `T = 4` prefetches `2`).
- `prefetcher_trigger.pdf`: `T = 8, S = 1` prefetches 4 lines (`[8..11]`) on Zen 3/4 and 6 lines (`[8..13]`) on Zen 5.
- `multiline_sweep.pdf`: Zen 3/4 cap `S = 1, 2` at 4 lines and scale `S = 3..10` to 14–15; Zen 5 scales linearly as `T - 2` across `S = 1..10`.
