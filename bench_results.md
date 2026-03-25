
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
| test | tracezl | N/A | N/A | N/A | N/A | 102.88 |
| test | zstd | -9 | 129.27 | 1018.02 | 2719.60 |  |
| test | gzip | -3 | 39.01 | 1054.38 | 1711.18 |  |
| test | xz | -1 | 127.58 | 1156.33 | 1575.57 |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |
| train | tracezl | N/A | N/A | N/A | N/A | 104.21 |
| train | zstd | -9 | 129.27 | 1014.87 | 2867.95 |  |
| train | gzip | -3 | 39.01 | 1074.31 | 1704.76 |  |
| train | xz | -1 | 127.58 | 1138.93 | 1517.12 |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |

### Balanced Tier (~200 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |
|-------|-------|-------|------:|----------------:|------------------:|------------------:|
| test | tracezl | trained | 366.21 | 236.24 | 422.36 | 102.88 |
| test | zstd | N/A | N/A | N/A | N/A |  |
| test | gzip | N/A | N/A | N/A | N/A |  |
| test | xz | N/A | N/A | N/A | N/A |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |
| train | tracezl | trained | 2541.63 | 230.33 | 453.18 | 104.21 |
| train | zstd | N/A | N/A | N/A | N/A |  |
| train | gzip | N/A | N/A | N/A | N/A |  |
| train | xz | N/A | N/A | N/A | N/A |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |

