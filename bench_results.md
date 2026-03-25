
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
| test | tracezl | trained | 754.58 | 656.00 | 1101.81 | 116.00 |
| test | zstd | -9 | 129.27 | 999.54 | 2690.63 |  |
| test | gzip | -3 | 39.01 | 1093.19 | 1711.77 |  |
| test | xz | -2 | 155.99 | 804.99 | 1544.71 |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |
| train | tracezl | trained | 838.21 | 692.01 | 1095.05 | 109.20 |
| train | zstd | -9 | 129.27 | 1011.99 | 2846.08 |  |
| train | gzip | -3 | 39.01 | 1096.01 | 1753.12 |  |
| train | xz | -1 | 127.58 | 1170.50 | 1587.62 |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |

### Balanced Tier (~200 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |
|-------|-------|-------|------:|----------------:|------------------:|------------------:|
| test | tracezl | N/A | N/A | N/A | N/A | 116.00 |
| test | zstd | -15 | 132.44 | 378.34 | 2797.75 |  |
| test | gzip | N/A | N/A | N/A | N/A |  |
| test | xz | N/A | N/A | N/A | N/A |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |
| train | tracezl | N/A | N/A | N/A | N/A | 109.20 |
| train | zstd | -15 | 132.44 | 379.80 | 2759.83 |  |
| train | gzip | N/A | N/A | N/A | N/A |  |
| train | xz | N/A | N/A | N/A | N/A |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |

