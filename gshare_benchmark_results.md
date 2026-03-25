# Baseline vs Gshare Branch Predictor Benchmark Results

## Configuration

- Trace: 401.bzip2-7B (DPC3 SPEC CPU)
- Subset size: 385,024 bytes (6,016 instructions)
- Baseline: tracezl with gshare disabled (field-stream ACE only)
- Gshare: tracezl with gshare branch predictor enabled (grid search selected history_bits=8)
- Threads: 1 (single-threaded for consistent measurement)

## Results

| Mode | Ratio | Compressed Size | Compress MB/s | Decompress MB/s | Training Time |
|------|-------|-----------------|---------------|-----------------|---------------|
| **baseline** | 209.25x | 1,840 bytes | 27.2 | 37.5 | 37s |
| **gshare** | **253.97x** | **1,516 bytes** | 21.4 | 37.5 | 193s |

## Analysis

- Gshare improves compression ratio by **21%** over the baseline (253.97x vs 209.25x)
- Compressed size reduced by **18%** (1,516 vs 1,840 bytes)
- Compression throughput is slightly lower due to gshare prediction overhead
- Decompression throughput is unchanged
- Training takes longer due to grid search over 5 history_bits candidates

## Round-trip Verification

Both baseline and gshare modes produce byte-identical output after compress + decompress (PASS).

## Methodology

- Baseline mode uses `--no-gshare` flag, which sets `enabled=false` in the config
  wrapper. The custom codec still splits records into field streams but skips the
  gshare prediction transform on branch_taken values.
- Gshare mode applies the gshare branch predictor to transform branch_taken values
  into prediction residuals before ACE compression, reducing branch-field entropy.
- Grid search evaluates history_bits candidates {8, 10, 12, 14, 16} by actual
  compression ratio on a 1MB evaluation slice, selecting the best Pareto frontier
  candidate across all runs.
- Both modes use identical trace subsets and measurement methodology.
