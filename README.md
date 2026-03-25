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
- **N/A policy**: Codecs marked N/A when too slow (< 50% of tier target) or too fast (> 3x tier target) at any available level
- **Calibration size**: Same as benchmark subset (100 MB) to ensure calibrated speeds match published results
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
| test | tracezl | trained | 754.58 | 656.00 | 1101.81 | 116.00 |
| test | zstd | -9 | 129.27 | 999.54 | 2690.63 | |
| test | gzip | -3 | 39.01 | 1093.19 | 1711.77 | |
| test | xz | -2 | 155.99 | 804.99 | 1544.71 | |
| test | bzip2 | N/A | N/A | N/A | N/A | |
| train | tracezl | trained | 838.21 | 692.01 | 1095.05 | 109.20 |
| train | zstd | -9 | 129.27 | 1011.99 | 2846.08 | |
| train | gzip | -3 | 39.01 | 1096.01 | 1753.12 | |
| train | xz | -1 | 127.58 | 1170.50 | 1587.62 | |
| train | bzip2 | N/A | N/A | N/A | N/A | |

#### Balanced Tier (~200 MB/s target)

| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training (s) |
|-------|-------|-------|------:|----------------:|------------------:|-------------:|
| test | tracezl | N/A | N/A | N/A | N/A | 116.00 |
| test | zstd | -15 | 132.44 | 378.34 | 2797.75 | |
| test | gzip | N/A | N/A | N/A | N/A | |
| test | xz | N/A | N/A | N/A | N/A | |
| test | bzip2 | N/A | N/A | N/A | N/A | |
| train | tracezl | N/A | N/A | N/A | N/A | 109.20 |
| train | zstd | -15 | 132.44 | 379.80 | 2759.83 | |
| train | gzip | N/A | N/A | N/A | N/A | |
| train | xz | N/A | N/A | N/A | N/A | |
| train | bzip2 | N/A | N/A | N/A | N/A | |

<!-- BENCHMARK_RESULTS_END -->

### Calibrated Levels (per-trace, on 100 MB subset)

Calibration runs per-trace on the actual benchmark subset. Levels may differ between traces.

| Codec | test Fast | test Balanced | train Fast | train Balanced |
|-------|----------|--------------|-----------|---------------|
| tracezl | trained (656 MB/s) | N/A (>600 MB/s) | trained (692 MB/s) | N/A (>600 MB/s) |
| zstd | -9 (1055 MB/s) | -15 (365 MB/s) | -9 (996 MB/s) | -15 (376 MB/s) |
| gzip | -3 (1072 MB/s) | N/A (max 43 MB/s) | -3 (1096 MB/s) | N/A (max 51 MB/s) |
| xz | -2 (916 MB/s) | N/A (max 34 MB/s) | -1 (1170 MB/s) | N/A (max 36 MB/s) |
| bzip2 | N/A (max 73 MB/s) | N/A (max 73 MB/s) | N/A (max 77 MB/s) | N/A (max 77 MB/s) |

### Key Observations

- **tracezl achieves 755-838x compression ratio at 656-692 MB/s** (fast tier) with 10 MB chunks and 2 threads, making it competitive in the fast tier while providing 5-6x better ratio than zstd (129x) and xz (128-156x)
- With proper multi-threading (smaller chunks), tracezl is too fast for the balanced tier (~200 MB/s) and belongs in the fast tier
- At the balanced tier, only zstd -15 qualifies (365-380 MB/s, 132x ratio); all other codecs are either too fast or too slow
- Standard codecs exhibit bimodal speed on ChampSim trace data: very fast (>1000 MB/s at low effort) or very slow (<80 MB/s at high effort)
- Per-trace calibration reveals trace-dependent level selection: xz calibrated to -2 on `test.trace` but -1 on `train.trace`
- Compression ratio varies by trace content: `train.trace` yields 838x vs `test.trace` at 755x
- tracezl training takes ~109-116s on 10 MB slices; the model is reusable across similar traces

## License

See individual source files for license information.
