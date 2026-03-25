
## Benchmark Results

- Subset size: 100 MB (record-aligned at 64 bytes)
- Training subset: 10 MB
- Runs per codec per tier: 3 (median reported)
- Noise elimination: all I/O on tmpfs (/dev/shm), warmup run before measurement
- Throughput = original_bytes / wall_clock_seconds
- N/A threshold: codec marked N/A if speed < 50% of tier target (too slow) or > 3x tier target (too fast)

### Fast Tier (~1000 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |
|-------|-------|-------|------:|----------------:|------------------:|------------------:|
| test | tracezl | N/A | N/A | N/A | N/A | 112.50 |
| test | zstd | -9 | 129.27 | 1020.62 | 2847.78 |  |
| test | gzip | -3 | 39.01 | 1069.33 | 1700.79 |  |
| test | xz | -1 | 127.58 | 1081.01 | 1569.95 |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |
| train | tracezl | N/A | N/A | N/A | N/A | 110.55 |
| train | zstd | -9 | 129.27 | 1037.76 | 2884.17 |  |
| train | gzip | -3 | 39.01 | 1077.35 | 1734.96 |  |
| train | xz | -1 | 127.58 | 1120.44 | 1276.65 |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |

### Balanced Tier (~200 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |
|-------|-------|-------|------:|----------------:|------------------:|------------------:|
| test | tracezl | trained | 3105.23 | 294.19 | 470.84 | 112.50 |
| test | zstd | N/A | N/A | N/A | N/A |  |
| test | gzip | N/A | N/A | N/A | N/A |  |
| test | xz | N/A | N/A | N/A | N/A |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |
| train | tracezl | trained | 3300.83 | 209.02 | 386.82 | 110.55 |
| train | zstd | N/A | N/A | N/A | N/A |  |
| train | gzip | N/A | N/A | N/A | N/A |  |
| train | xz | N/A | N/A | N/A | N/A |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |

