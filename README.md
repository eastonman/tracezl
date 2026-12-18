# tracezl

[![CI](https://github.com/eastonman/tracezl/actions/workflows/ci.yml/badge.svg)](https://github.com/eastonman/tracezl/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-0072b2.svg)](LICENSE)
[![OpenZL 0.3.0](https://img.shields.io/badge/OpenZL-0.3.0-009e73.svg)](https://github.com/facebook/openzl)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-475569.svg)](CMakeLists.txt)

**Lossless microarchitecture-aware compression for 64-byte ChampSim instruction traces.**

`tracezl` pairs a stateful hardware predictor codec (`!tracezl.fused`) with [OpenZL 0.3.0](https://github.com/facebook/openzl) and a self-contained, seekable `TZL1` container. Across seven 16 MiB workloads it produces archives **1.33–6.22x smaller** than `xz -6` (`1.48–6.77x` with `--preset max`) at **54–96x faster** single-threaded compression, and on full 119.21 GiB DPC3 traces it shrinks original `.xz` files by **1.96–143x** while sustaining **933–2,301 MiB/s** single-threaded pipe decompression for ChampSim.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/hero_16m_bpi-dark.svg">
  <img src="docs/assets/hero_16m_bpi-light.svg" alt="tracezl vs xz -6 compression efficiency in bits per instruction across 7 workloads">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/tradeoff_16m-dark.svg">
  <img src="docs/assets/tradeoff_16m-light.svg" alt="Compression and decompression throughput vs bits per instruction trade-off">
</picture>

---

## Quickstart

```bash
# 1. Re-compress an existing .champsimtrace.xz archive (parallel encoding)
xz -dc 602.gcc_s-2226B.champsimtrace.xz \
  | tracezl compress - -o 602.gcc_s-2226B.tzl --preset default -s 256M -t 16

# 2. Stream directly into ChampSim (single-threaded, bounded memory, optional skip)
tracezl decompress 602.gcc_s-2226B.tzl -c -q --skip-instructions 200000000 | champsim ...

# 3. Verify integrity and inspect container metadata
tracezl verify 602.gcc_s-2226B.tzl
tracezl info -v test/golden/sample_default.tzl
```

```text
File: test/golden/sample_default.tzl
Container: TZL1 v1
Schema ID: 1 (record size: 64 bytes)
Frames: 4
Instructions: 1000
Uncompressed bytes: 64000
Compressed bytes: 2881
Compression ratio: 22.215x (23.048 bits/instr)
Stream XXH64: 0x780baf07dd4a2b05
Seek index: present (84 bytes)

Frame table:
  [0] offset=24 record_bytes=674 instrs=256 range=[0, 256)
  [1] offset=698 record_bytes=696 instrs=256 range=[256, 512)
  [2] offset=1394 record_bytes=687 instrs=256 range=[512, 768)
  [3] offset=2081 record_bytes=680 instrs=232 range=[768, 1000)
```

---

## How It Works

Instead of feeding opaque 64-byte structs to a byte-level LZ matcher, `tracezl` models instruction-stream structure before entropy coding:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/architecture-dark.svg">
  <img src="docs/assets/architecture-light.svg" alt="tracezl compression and streaming architecture pipeline">
</picture>

1. **Microarchitecture prediction (`!tracezl.fused`, codec ID `204`):** A per-frame 2-way 16K PC cache eliminates repeated static operands; a BTB + fallthrough + call-length-learning RAS predicts next-IP; a `bimodal + gshare` tournament predictor folds branch outcomes; and a 2-bit hysteresis stride + approximate-RSP tracker predicts load/store addresses.
2. **Typed OpenZL 0.3.0 graphs (pinned wire format `27`):** The six residual streams (`ctrl`, `pc_miss`, `ip`, `branch`, `store_mem`, `load_mem`) are routed through an embedded 2.60 KiB universal ACE model (`default`), a fast fixed graph (`fast`), or a 9-way brute-force selector with `SparseNum` and sorted tokenization (`max`).
3. **Self-contained `TZL1` v1 container:** Independent frames carry per-frame seeded `XXH32`, stream-wide `XXH64`, and a trailing `SEEK_INDEX` for O(1) frame fast-forwarding (`--skip-instructions`). No external config or model file is required to decode.
4. **Unconditionally byte-exact:** Every `64 * N`-byte trace round-trips bit-for-bit, including non-boolean flags, arbitrary register IDs, and empty inputs.

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) and [`docs/FORMAT.md`](docs/FORMAT.md) for full codec and wire details.

---

## Full 119.21 GiB DPC3 Traces & Frame-Size Scaling

All six complete DPC3 traces below (`2,000,000,000` instructions, `119.21 GiB` raw each) were transcoded directly from their distributed `.champsimtrace.xz` archives and verified lossless.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/full_traces_dpc3-dark.svg">
  <img src="docs/assets/full_traces_dpc3-light.svg" alt="Full 119.21 GiB DPC3 traces: compressed archive size vs original xz">
</picture>

| Full Trace (119.21 GiB raw) | Original `.xz` | `default / 256M` | `max` (256M, bzip2 64M) | Best vs. `.xz` | 1T Pipe Decomp |
|---|---:|---:|---:|---:|---:|
| `619.lbm_s-3766B` | 807.2 MiB | 9.49 MiB | **5.65 MiB** (21,622x) | **143.0x smaller** | 1,984 MiB/s |
| `602.gcc_s-2226B` | 831.8 MiB | **46.91 MiB** (2,602x) | — | **17.7x smaller** | 1,743 MiB/s |
| `603.bwaves_s-1080B` | 37.79 MiB | 25.28 MiB | **9.84 MiB** (12,404x) | **3.84x smaller** | 2,301 MiB/s |
| `401.bzip2-7B` | 630.15 MiB | 207.01 MiB | **175.91 MiB** (694x) | **3.58x smaller** | 1,334 MiB/s |
| `605.mcf_s-1644B` | 1,010.5 MiB | **384.35 MiB** (318x) | — | **2.63x smaller** | 1,893 MiB/s |
| `471.omnetpp-188B` | 1,000.6 MiB | **510.55 MiB** (239x) | — | **1.96x smaller** | 933 MiB/s |

Larger frames amortize predictor warm-up across more instructions while single-threaded decoder RSS scales linearly (`~1.1x` frame size):

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/framesize_scaling-dark.svg">
  <img src="docs/assets/framesize_scaling-light.svg" alt="Frame-size scaling from 4 MiB to 512 MiB: bits per instruction vs decoder memory">
</picture>

### Choosing a Preset & Frame Size

| Use Case | Recommended Flags | 1T Decode RSS | Notes |
|---|---|---:|---|
| 64-core ChampSim sweeps | `--preset default -s 16M` | ~22 MiB | CLI default; 64 concurrent sims fit in ~1.4 GiB |
| Fast batch re-compression | `--preset default -s 64M -t 16` | ~75 MiB | Balanced disk savings and seek granularity |
| Cold archival storage | `--preset default -s 256M -t 16` | ~285 MiB | Shrinks multi-GiB `.xz` corpora fast |
| Maximum archival ratio | `--preset max -s 256M -t 16` | ~285 MiB | Slowest encode; up to 21,622x on regular traces |

Full tables and reproduction commands live in [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md) and [`bench/results/benchmarks.json`](bench/results/benchmarks.json).

---

## Build & Install

### Nix (recommended, reproducible)

```bash
nix build --no-update-lock-file .#default   # Full CLI (with OpenZL training support)
nix build --no-update-lock-file .#runtime   # Minimal runtime CLI (no training deps)
nix build --no-update-lock-file .#static    # Statically linked musl binary
nix flake check --no-update-lock-file       # clang-format, zizmor, chart sync, CTest & smoke tests
```

### Standalone CMake (non-Nix, C++17)

```bash
cmake -G Ninja --preset release
cmake --build --preset release --parallel
ctest --preset release
```

CMake automatically fetches OpenZL 0.3.0, zstd 1.5.7, lz4 1.10.0, and CLI11 when not already installed on the host. Use `--preset release-runtime` to omit training dependencies, or `--preset asan-ubsan` for sanitizer testing.

---

## When Not to Use `tracezl`

- **Non-ChampSim formats:** `tracezl` only accepts 64-byte ChampSim v1 records (`input_bytes % 64 == 0`). For arbitrary binaries, text logs, or custom instruction schemas, use `zstd` or `xz`.
- **Sub-MiB micro-traces or ultra-fast scratch decompression:** General-purpose `zstd -3` decodes 2–3x faster on small traces if archive size is not your bottleneck.
- **Tight memory with giant frames:** A single-threaded decoder allocates `~1.1x` the archive's frame size. Do not encode archives with `-s 256M` if you plan to run 64 concurrent single-core ChampSim processes on a host with less than 24 GiB RAM—use `-s 16M` instead.

---

## Format Stability & Documentation

The **`TZL1` v1** wire format and `!tracezl.fused` codec ID `204` (pinned to OpenZL format version `27`) are frozen for v1.x: any archive written by `tracezl` v1.0.0 remains decodable across future v1.x releases without sidecar files.

- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — Predictor pipeline, emitted streams, and universal ACE graph
- [`docs/FORMAT.md`](docs/FORMAT.md) — Frozen `TZL1` v1 binary specification and compatibility guarantees
- [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md) — Complete benchmark tables and chart regeneration (`bench/plot.py`)
- [`docs/CHAMPSIM_INTEGRATION.md`](docs/CHAMPSIM_INTEGRATION.md) — Drop-in ChampSim `tracereader.cc` patch and sweep sizing
- [`CHANGELOG.md`](CHANGELOG.md) — Release history

## Citation & License

If you use `tracezl` in academic work, please cite it using [`CITATION.cff`](CITATION.cff) (or GitHub's *Cite this repository* button).

Licensed under the [MIT License](LICENSE).
