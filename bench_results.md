
## Benchmark Results

- Subset size: 100 MB (record-aligned at 64 bytes)
- Training subset: 10 MB
- Runs per codec per tier: 3 (median reported)
- Noise elimination: all I/O on tmpfs (/dev/shm), warmup run before measurement
- Throughput = original_bytes / wall_clock_seconds
- N/A threshold: codec marked N/A if max calibrated speed < 50% of tier target

### Fast Tier (~1000 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |
|-------|-------|-------|------:|----------------:|------------------:|------------------:|
| test | tracezl | N/A | N/A | N/A | N/A | 98.62 |
| test | zstd | --fast=1 | 92.04 | 4141.30 | 2694.32 |  |
| test | gzip | -1 | 36.49 | 1201.30 | 1679.68 |  |
| test | xz | N/A | N/A | N/A | N/A |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |
| train | tracezl | N/A | N/A | N/A | N/A | 113.46 |
| train | zstd | --fast=1 | 92.04 | 4238.36 | 2807.72 |  |
| train | gzip | -1 | 36.49 | 1201.96 | 1640.63 |  |
| train | xz | N/A | N/A | N/A | N/A |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |

### Balanced Tier (~200 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |
|-------|-------|-------|------:|----------------:|------------------:|------------------:|
| test | tracezl | trained | 2971.05 | 251.21 | 460.50 | 98.62 |
| test | zstd | -9 | 129.27 | 1031.32 | 2597.80 |  |
| test | gzip | N/A | N/A | N/A | N/A |  |
| test | xz | -2 | 155.99 | 789.92 | 1492.27 |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |
| train | tracezl | trained | 3279.66 | 218.35 | 432.48 | 113.46 |
| train | zstd | -9 | 129.27 | 998.83 | 2656.67 |  |
| train | gzip | N/A | N/A | N/A | N/A |  |
| train | xz | -2 | 155.99 | 812.34 | 1593.42 |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |

