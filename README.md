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
- **Subset policy**: Record-aligned front subsets (~100MB) from each trace

tracezl training time is reported separately since other tools require no training step.

### Running Benchmarks

```bash
nix develop
./benchmark.sh <trace_dir_or_file> [--subset-mb 100] [--runs 3]
```

### Results

Results will be populated after running `benchmark.sh` on representative traces.

<!-- BENCHMARK_RESULTS_START -->

**Dataset**: ChampSim DPC4 SPEC17 traces (10MB record-aligned subsets, 2 threads)

#### Fast Tier (~1000 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |
|-------|-------|-------|------:|----------------:|------------------:|-------------------:|
| train | tracezl | trained | 963.49 | 196.13 | 375.07 | 123.28 |
| train | zstd | --fast=9 | 28.65 | 1223.09 | 1266.78 | |
| train | gzip | -1 | 36.42 | 600.09 | 768.22 | |
| train | xz | -0 | 116.77 | 422.27 | 819.00 | |
| train | bzip2 | N/A | N/A | N/A | N/A | |
| test | tracezl | trained | 848.15 | 190.11 | 371.33 | 139.11 |
| test | zstd | --fast=9 | 28.65 | 1115.82 | 1244.24 | |
| test | gzip | -1 | 36.42 | 604.96 | 740.79 | |
| test | xz | -0 | 116.77 | 474.18 | 789.14 | |
| test | bzip2 | N/A | N/A | N/A | N/A | |

#### Balanced Tier (~200 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |
|-------|-------|-------|------:|----------------:|------------------:|-------------------:|
| train | tracezl | trained | 963.49 | 200.90 | 345.07 | 123.28 |
| train | zstd | -7 | 116.07 | 456.35 | 1056.97 | |
| train | gzip | -9 | 52.06 | 45.45 | 768.46 | |
| train | xz | -2 | 153.85 | 215.77 | 622.04 | |
| train | bzip2 | -1 | 91.37 | 68.72 | 253.47 | |
| test | tracezl | trained | 848.15 | 197.71 | 349.05 | 139.11 |
| test | zstd | -7 | 116.07 | 413.89 | 1006.54 | |
| test | gzip | -9 | 52.06 | 45.91 | 751.71 | |
| test | xz | -2 | 153.85 | 218.76 | 645.57 | |
| test | bzip2 | -1 | 91.37 | 68.73 | 262.89 | |

<!-- BENCHMARK_RESULTS_END -->

### Key Observations

- **tracezl achieves 850-960x compression ratios** on ChampSim traces — 6-8x better than the next best (xz at ~117-154x) and 24-34x better than zstd
- Field-aware compression is the key advantage: by separating instruction pointer streams from branch flags from memory addresses, each field's patterns are exploited independently
- At the balanced tier (~200 MB/s), tracezl compresses at comparable speed to xz while achieving 5-6x better ratio
- At the fast tier, only `zstd --fast=9` reaches ~1000 MB/s; bzip2 is too slow at any level
- tracezl training takes ~2 minutes per 10MB trace but produces a model reusable across similar traces
- gzip and bzip2 cannot match the target speeds at any level, but are included for completeness

## License

See individual source files for license information.
