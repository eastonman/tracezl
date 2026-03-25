
## Benchmark Results

Methodology: matched-speed-tier comparison with 3 runs per codec, median reported.
Noise elimination: all I/O on tmpfs (/dev/shm), warmup run before measurement.
Throughput = original_bytes / wall_clock_seconds.

### Fast Tier (~1000 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time |
|-------|-------|-------|------:|----------------:|------------------:|--------------:|
| train | tracezl | trained | 963.49 | 196.13 | 375.07 | 123.28 |
| train | zstd | --fast=9 | 28.65 | 1223.09 | 1266.78 |  |
| train | gzip | -1 | 36.42 | 600.09 | 768.22 |  |
| train | xz | -0 | 116.77 | 422.27 | 819.00 |  |
| train | bzip2 | N/A | N/A | N/A | N/A |  |
| test | tracezl | trained | 848.15 | 190.11 | 371.33 | 139.11 |
| test | zstd | --fast=9 | 28.65 | 1115.82 | 1244.24 |  |
| test | gzip | -1 | 36.42 | 604.96 | 740.79 |  |
| test | xz | -0 | 116.77 | 474.18 | 789.14 |  |
| test | bzip2 | N/A | N/A | N/A | N/A |  |

### Balanced Tier (~200 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time |
|-------|-------|-------|------:|----------------:|------------------:|--------------:|
| train | tracezl | trained | 963.49 | 200.90 | 345.07 | 123.28 |
| train | zstd | -7 | 116.07 | 456.35 | 1056.97 |  |
| train | gzip | -9 | 52.06 | 45.45 | 768.46 |  |
| train | xz | -2 | 153.85 | 215.77 | 622.04 |  |
| train | bzip2 | -1 | 91.37 | 68.72 | 253.47 |  |
| test | tracezl | trained | 848.15 | 197.71 | 349.05 | 139.11 |
| test | zstd | -7 | 116.07 | 413.89 | 1006.54 |  |
| test | gzip | -9 | 52.06 | 45.91 | 751.71 |  |
| test | xz | -2 | 153.85 | 218.76 | 645.57 |  |
| test | bzip2 | -1 | 91.37 | 68.73 | 262.89 |  |

