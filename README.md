# tracezl

A compression tool for [ChampSim](https://github.com/ChampSim/ChampSim) CPU simulation traces, built on [OpenZL](https://github.com/facebook/openzl).

tracezl exploits the structured, fixed-width format of ChampSim traces to achieve compression ratios far beyond what general-purpose compressors can reach on the same data, by splitting each 64-byte instruction record into independent field streams and compressing each with a dedicated Adaptive Context Encoder (ACE).

## ChampSim Trace Format

Each trace file is a sequence of 64-byte instruction records:

| Field | Size | Description |
|-------|------|-------------|
| `ip` | 8 bytes | Instruction pointer (program counter) |
| `is_branch` | 1 byte | Branch instruction flag |
| `branch_taken` | 1 byte | Branch taken flag |
| `destination_registers` | 2 bytes | Output register indices |
| `source_registers` | 4 bytes | Input register indices |
| `destination_memory` | 16 bytes | Output memory addresses |
| `source_memory` | 32 bytes | Input memory addresses |

## Architecture

```
src/
  champsim_trace.h   — Trace record struct and field schema (constexpr definitions)
  common.h/cpp       — OpenZL graph registration and dispatch function
  config_io.h        — Shared file I/O helpers (config loading, file open)
  frame_reader.h/cpp — Buffer-oriented compressed frame boundary detection
  compressor.h       — Function declarations for train/compress/decompress
  train.cpp          — Compressor training pipeline
  compress.cpp       — Multi-threaded chunk-based compression
  decompress.cpp     — Frame-boundary-aware parallel decompression
  main.cpp           — CLI entry point (CLI11)
test/
  test_frame_reader.cpp — Unit tests for frame boundary detection
  smoke_test.sh         — Round-trip integrity verification script
  sample.trace          — 64KB test trace (1000 instructions)
benchmark.sh            — Matched-speed-tier benchmark script
```

**Compression pipeline**: The dispatch function in `common.cpp` splits each 64-byte instruction into 7 field streams (IP, branch flags, registers, memory addresses). Each stream is routed to a dedicated ACE graph trained to exploit field-specific patterns (e.g., spatial locality in IPs, temporal patterns in branch flags). This field-separation approach is why tracezl dramatically outperforms generic compressors on trace data.

## Building

### Prerequisites

- [Nix](https://nixos.org/download.html) package manager with flakes enabled

### Build

```bash
# Full build (produces result/bin/tracezl)
nix build -L

# Development build
nix develop
mkdir -p build && cd build
cmake ..
make -j$(nproc)
```

### Run Tests

```bash
nix develop
cd build
ctest --output-on-failure   # Unit tests
cd ..
test/smoke_test.sh build/tracezl test/sample.trace  # Round-trip smoke test
```

## Usage

tracezl has three subcommands: `train`, `compress`, and `decompress`.

### Train a Compressor

```bash
tracezl train <trace_file> <output_config> [-t threads]
```

Training analyzes the trace to build an optimized compression model. This is a one-time step; the resulting config can be reused for any trace with similar characteristics.

```bash
# Train on a sample trace
tracezl train data/sample.trace model.config -t 4
```

### Compress a Trace

```bash
tracezl compress <trace_file> <output_file> <config_file> [-s chunk_size] [-t threads]
```

```bash
# Compress using the trained model
tracezl compress data/large.trace data/large.zl model.config -t 8

# With custom chunk size (default: 100MB)
tracezl compress data/large.trace data/large.zl model.config -s 52428800 -t 4
```

### Decompress a Trace

```bash
tracezl decompress <compressed_file> <output_file> <config_file> [-s chunk_size] [-t threads]
```

```bash
# Decompress
tracezl decompress data/large.zl data/restored.trace model.config -t 8
```

## Benchmarks

### Methodology

Benchmarks compare tracezl against standard compression tools using a **matched-speed-tier** approach:

- **Two tiers**: "fast" (~1000 MB/s) and "balanced" (~200 MB/s) compress throughput targets
- **Calibration**: For each tool, a calibration pass determines the compression level closest to each tier's target speed
- **Noise elimination**: All I/O runs on tmpfs (`/dev/shm`); a warmup run precedes timed measurements
- **Measurement**: 3 timed iterations per codec per tier; median reported
- **Throughput**: Computed as `original_bytes / wall_clock_seconds` for both compress and decompress
- **Subset policy**: Record-aligned front subsets (100 MB) from each trace
- **N/A policy**: Codecs marked N/A when their fastest level produces < 50% of the tier target speed
- **Training**: tracezl trains on a 10 MB slice for speed; training time reported separately since other tools require no training

### Running Benchmarks

```bash
nix develop
./benchmark.sh <trace_dir_or_file> [--subset-mb 100] [--train-mb 10] [--runs 3]
```

### Results

**Dataset**: ChampSim DPC4 SPEC17 traces (`test.trace` 500 MB, `train.trace` 100 MB)
**Subsets**: 100 MB record-aligned front portions, benchmarked on tmpfs (`/dev/shm`)
**Threads**: 2 (tracezl compress/decompress)

<!-- BENCHMARK_RESULTS_START -->

#### Fast Tier (~1000 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training (s) |
|-------|-------|-------|------:|----------------:|------------------:|-------------:|
| test | tracezl | N/A | N/A | N/A | N/A | 98.62 |
| test | zstd | --fast=1 | 92.04 | 4141.30 | 2694.32 | |
| test | gzip | -1 | 36.49 | 1201.30 | 1679.68 | |
| test | xz | N/A | N/A | N/A | N/A | |
| test | bzip2 | N/A | N/A | N/A | N/A | |
| train | tracezl | N/A | N/A | N/A | N/A | 113.46 |
| train | zstd | --fast=1 | 92.04 | 4238.36 | 2807.72 | |
| train | gzip | -1 | 36.49 | 1201.96 | 1640.63 | |
| train | xz | N/A | N/A | N/A | N/A | |
| train | bzip2 | N/A | N/A | N/A | N/A | |

#### Balanced Tier (~200 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training (s) |
|-------|-------|-------|------:|----------------:|------------------:|-------------:|
| test | tracezl | trained | 2971.05 | 251.21 | 460.50 | 98.62 |
| test | zstd | -9 | 129.27 | 1031.32 | 2597.80 | |
| test | gzip | N/A | N/A | N/A | N/A | |
| test | xz | -2 | 155.99 | 789.92 | 1492.27 | |
| test | bzip2 | N/A | N/A | N/A | N/A | |
| train | tracezl | trained | 3279.66 | 218.35 | 432.48 | 113.46 |
| train | zstd | -9 | 129.27 | 998.83 | 2656.67 | |
| train | gzip | N/A | N/A | N/A | N/A | |
| train | xz | -2 | 155.99 | 812.34 | 1593.42 | |
| train | bzip2 | N/A | N/A | N/A | N/A | |

<!-- BENCHMARK_RESULTS_END -->

### Calibrated Levels

| Codec | Fast Tier Level | Calibrated Speed | Balanced Tier Level | Calibrated Speed |
|-------|----------------|----------------:|--------------------:|----------------:|
| zstd | --fast=1 | 982 MB/s | -9 | 260 MB/s |
| gzip | -1 | 586 MB/s | N/A (max 48 MB/s) | N/A |
| xz | N/A (max 449 MB/s) | N/A | -2 | 229 MB/s |
| bzip2 | N/A (max 70 MB/s) | N/A | N/A (max 70 MB/s) | N/A |

### Key Observations

- **tracezl achieves 2970-3280x compression ratios** on 100 MB ChampSim trace subsets — 19-21x better than xz (156x) and 23-25x better than zstd (129x at balanced tier)
- Field-aware compression is the key advantage: splitting each 64-byte instruction into 7 field streams (IP, branch flags, registers, memory addresses) lets each ACE graph exploit field-specific patterns independently
- At the balanced tier (~200 MB/s), tracezl compresses at 218-251 MB/s while achieving 19-21x better ratio than xz at comparable speed
- At the fast tier (~1000 MB/s), only zstd and gzip qualify; tracezl, xz, and bzip2 cannot reach this speed
- gzip and bzip2 are too slow for even the balanced tier (48 MB/s and 70 MB/s respectively)
- tracezl training takes ~100-113s on 10 MB slices; the trained model is reusable across traces with similar characteristics

## License

See individual source files for license information.
