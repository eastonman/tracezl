# tracezl

**Trace compression for microarchitecture simulation.** `tracezl` v1.0.0 is a ChampSim-oriented trace compressor built on **OpenZL 0.3.0**. It combines a microarchitecture-aware fused predictor codec with a self-contained streaming container, delivering compression ratios that outperform general-purpose compressors while keeping single-threaded decompression above 700 MiB/s on a single core.

- **Codec:** `!tracezl.fused` — a fused predictor codec that models the instruction stream instead of treating it as generic bytes.
- **Container:** TZL1 — self-contained, checksummed, seekable, and pipe-friendly.
- **Presets:** `fast`, `default`, `max` — with an embedded universal ACE model and optional custom training.
- **Losslessness:** byte-exact for any `64 * N`-byte trace, unconditionally.

## Features

### Microarchitecture-aware fused predictor codec (`!tracezl.fused`)

The codec tracks the structural state of an instruction trace rather than relying on generic byte-level context:

- **2-way 16K PC cache** eliminating static register and opcode redundancy across instructions.
- **BTB + fallthrough + call-length-learning RAS** for control-flow prediction.
- **2-bit hysteresis per-PC stride predictor** with a stack tracker for memory-address prediction.
- **Tournament branch predictor** combining bimodal and gshare predictors.

### Self-contained TZL1 streaming container

- No sidecar configuration is required for decompression; everything needed is embedded in the stream.
- **Per-frame XXH32** and **stream-wide XXH64** checksums for integrity verification.
- **O(1) `SEEK_INDEX`** enabling `--skip-instructions` fast-forward without decoding from the start.
- Native **stdin/stdout piping** with clean `SIGPIPE` handling.
- Byte-exact round-trip for any trace whose length is a multiple of 64 bytes.

### Presets and model training

- Three built-in universal presets: `--preset fast | default | max`.
- `default` embeds a **2.60 KiB universal multi-category OpenZL ACE model** with automatic fallback across OpenZL versions.
- Optional custom model training with `tracezl train` for workload-specific gains.

## Benchmarks

### Methodology

- **Corpus:** seven representative trace workloads (`ai_bark`, `specint_gcc`, `graph_bfs`, `specfp_bwaves`, `cloud_arizona`, `specint_bzip2`, `specint_mcf`), each a 16 MiB trace.
- **tracezl configuration:** 4 MiB frames, single thread pinned to core 0, TZL1 container with `SEEK_INDEX`.
- **External tools:** single thread, `taskset -c 0`, whole-file compression and decompression.
- **Decompression column:** tracezl values are measured through the `decompress -c` pipe path; external tools are measured through their standard file decompression path.
- **Ratio:** original size divided by compressed size. **bits/instr:** compressed bits per trace instruction.

### 16 MiB workload corpus

| Trace | Tool | Comp (B) | Ratio | bits/instr | Comp 1T (MiB/s) | Decomp 1T (MiB/s) |
|---|---|---:|---:|---:|---:|---:|
| ai_bark | tracezl fast | 13,159 | 1,274.96x | 0.402 | 295.1 | 826.6 |
| ai_bark | tracezl default | 8,457 | 1,983.83x | 0.258 | 440.7 | 827.5 |
| ai_bark | tracezl max | 7,854 | 2,136.14x | 0.240 | 94.1 | 847.3 |
| ai_bark | xz -6 | 39,488 | 424.87x | 1.205 | 6.5 | 1,157.6 |
| ai_bark | zstd -15 | 77,371 | 216.84x | 2.361 | 209.1 | 1,883.1 |
| ai_bark | zstd -3 | 103,531 | 162.05x | 3.160 | 728.9 | 2,701.2 |
| ai_bark | lz4 -1 | 774,530 | 21.66x | 23.637 | 1,062.4 | 1,322.1 |
| cloud_arizona | tracezl fast | 40,323 | 416.07x | 1.231 | 438.6 | 788.6 |
| cloud_arizona | tracezl default | 30,960 | 541.90x | 0.945 | 422.0 | 800.6 |
| cloud_arizona | tracezl max | 29,169 | 575.17x | 0.890 | 22.5 | 735.7 |
| cloud_arizona | xz -6 | 49,288 | 340.39x | 1.504 | 6.9 | 1,200.1 |
| cloud_arizona | zstd -15 | 64,620 | 259.63x | 1.972 | 138.0 | 2,029.9 |
| cloud_arizona | zstd -3 | 95,781 | 175.16x | 2.923 | 723.6 | 2,566.5 |
| cloud_arizona | lz4 -1 | 640,967 | 26.17x | 19.561 | 1,074.3 | 1,442.2 |
| graph_bfs | tracezl fast | 24,955 | 672.30x | 0.762 | 452.6 | 786.5 |
| graph_bfs | tracezl default | 18,774 | 893.64x | 0.573 | 478.5 | 808.5 |
| graph_bfs | tracezl max | 16,049 | 1,045.37x | 0.490 | 33.5 | 784.4 |
| graph_bfs | xz -6 | 100,968 | 166.16x | 3.081 | 5.0 | 941.0 |
| graph_bfs | zstd -15 | 185,339 | 90.52x | 5.656 | 98.7 | 1,968.8 |
| graph_bfs | zstd -3 | 239,629 | 70.01x | 7.313 | 663.7 | 2,228.0 |
| graph_bfs | lz4 -1 | 614,768 | 27.29x | 18.761 | 1,123.9 | 1,528.6 |
| specfp_bwaves | tracezl fast | 27,354 | 613.34x | 0.835 | 451.0 | 789.0 |
| specfp_bwaves | tracezl default | 21,346 | 785.97x | 0.651 | 456.5 | 814.3 |
| specfp_bwaves | tracezl max | 19,208 | 873.45x | 0.586 | 41.6 | 774.8 |
| specfp_bwaves | xz -6 | 28,484 | 589.00x | 0.869 | 7.8 | 1,270.7 |
| specfp_bwaves | zstd -15 | 50,423 | 332.73x | 1.539 | 118.3 | 2,472.3 |
| specfp_bwaves | zstd -3 | 74,319 | 225.75x | 2.268 | 788.7 | 2,807.3 |
| specfp_bwaves | lz4 -1 | 595,877 | 28.16x | 18.185 | 1,150.0 | 1,581.7 |
| specint_bzip2 | tracezl fast | 50,265 | 333.78x | 1.534 | 420.1 | 793.6 |
| specint_bzip2 | tracezl default | 40,089 | 418.50x | 1.223 | 391.4 | 795.0 |
| specint_bzip2 | tracezl max | 37,597 | 446.24x | 1.147 | 11.7 | 816.5 |
| specint_bzip2 | xz -6 | 103,912 | 161.46x | 3.171 | 6.5 | 1,011.6 |
| specint_bzip2 | zstd -15 | 144,293 | 116.27x | 4.403 | 104.3 | 2,356.5 |
| specint_bzip2 | zstd -3 | 188,302 | 89.10x | 5.747 | 685.3 | 2,594.2 |
| specint_bzip2 | lz4 -1 | 825,541 | 20.32x | 25.194 | 997.9 | 1,527.8 |
| specint_gcc | tracezl fast | 14,411 | 1,164.20x | 0.440 | 529.1 | 760.4 |
| specint_gcc | tracezl default | 8,814 | 1,903.47x | 0.269 | 528.0 | 853.6 |
| specint_gcc | tracezl max | 8,100 | 2,071.26x | 0.247 | 61.6 | 832.7 |
| specint_gcc | xz -6 | 54,820 | 306.04x | 1.673 | 5.8 | 1,039.9 |
| specint_gcc | zstd -15 | 108,964 | 153.97x | 3.325 | 111.7 | 2,284.5 |
| specint_gcc | zstd -3 | 124,569 | 134.68x | 3.802 | 701.0 | 2,248.9 |
| specint_gcc | lz4 -1 | 460,910 | 36.40x | 14.066 | 1,143.4 | 1,589.8 |
| specint_mcf | tracezl fast | 101,010 | 166.09x | 3.083 | 378.0 | 748.9 |
| specint_mcf | tracezl default | 93,465 | 179.50x | 2.852 | 355.4 | 822.5 |
| specint_mcf | tracezl max | 84,007 | 199.71x | 2.564 | 9.0 | 728.6 |
| specint_mcf | xz -6 | 139,216 | 120.51x | 4.249 | 6.6 | 989.0 |
| specint_mcf | zstd -15 | 153,391 | 109.38x | 4.681 | 80.6 | 2,218.5 |
| specint_mcf | zstd -3 | 228,104 | 73.55x | 6.961 | 671.1 | 2,380.4 |
| specint_mcf | lz4 -1 | 892,283 | 18.80x | 27.230 | 959.3 | 1,449.8 |

### 100 MiB `train.trace`

| Preset | Comp (B) | Ratio | bits/instr | 1T pipe decode (MiB/s) |
|---|---:|---:|---:|---:|
| fast | 81,446 | 1,287.45x | 0.398 | 990.4 |
| default | 68,835 | 1,523.32x | 0.336 | 1,110.6 |
| max | 44,507 | 2,355.98x | 0.217 | 1,031.9 |

Single-threaded pipe decode stays in the **990–1,111 MiB/s** range across presets. For comparison, `xz -6` achieves **178x** on the same trace.

### Large-frame scaling (full traces)

Frame size (`-s`) defaults to **16 MiB** and scales up to **512 MiB** for archival compaction of multi-GiB traces. Larger frames amortize per-frame predictor warm-up and container metadata across more instructions at a linear cost in single-threaded peak RSS (`~1.1x` frame size).

| Trace | Raw Size | Preset / Frame | Compressed | Ratio | bits/instr | 1T pipe decode | 1T peak RSS |
|---|---:|---|---:|---:|---:|---:|---:|
| `test.trace` | 500 MiB | default / 4M | 740.3 KiB | 708.2x | 0.723 | 2,078.5 MiB/s | 9.0 MiB |
| `test.trace` | 500 MiB | default / 16M | 384.7 KiB | 1,362.9x | 0.376 | 1,921.3 MiB/s | 21.0 MiB |
| `test.trace` | 500 MiB | default / 64M | 280.6 KiB | 1,868.6x | 0.274 | 1,654.1 MiB/s | 75.0 MiB |
| `test.trace` | 500 MiB | default / 256M | 233.7 KiB | 2,191.2x | 0.234 | 1,271.8 MiB/s | 282.5 MiB |
| `test.trace` | 500 MiB | max / 16M | 249.2 KiB | 2,104.0x | 0.243 | 2,079.5 MiB/s | 21.0 MiB |
| `test.trace` | 500 MiB | max / 64M | 142.4 KiB | 3,682.9x | 0.139 | 1,855.3 MiB/s | 75.0 MiB |
| `test.trace` | 500 MiB | max / 256M | 100.0 KiB | 5,122.2x | 0.100 | 1,280.4 MiB/s | 282.5 MiB |
| `test.trace` | 500 MiB | max / 512M | 83.9 KiB | 6,101.8x | 0.084 | 896.1 MiB/s | 539.5 MiB |
| `603.bwaves_s-1080B` (full DPC3) | 119.21 GiB | original `.xz` | 37.79 MiB | 3,230.6x | 0.158 | — | — |
| `603.bwaves_s-1080B` (full DPC3) | 119.21 GiB | default / 16M | 87.66 MiB | 1,392.6x | 0.368 | 2,280.0 MiB/s | 24.0 MiB |
| `603.bwaves_s-1080B` (full DPC3) | 119.21 GiB | default / 64M | 46.58 MiB | 2,620.6x | 0.195 | 1,606.4 MiB/s | 75.0 MiB |
| `603.bwaves_s-1080B` (full DPC3) | 119.21 GiB | max / 64M | 30.00 MiB | 4,069.7x | 0.126 | 2,261.5 MiB/s | 75.0 MiB |
| `603.bwaves_s-1080B` (full DPC3) | 119.21 GiB | default / 256M | 25.28 MiB | 4,828.0x | 0.106 | 1,586.0 MiB/s | 285.4 MiB |
| `603.bwaves_s-1080B` (full DPC3) | 119.21 GiB | max / 256M | 9.84 MiB | 12,403.5x | 0.041 | 2,300.9 MiB/s | 282.6 MiB |
| `401.bzip2-7B` (full DPC3) | 119.21 GiB | original `.xz` | 630.15 MiB | 193.7x | 2.643 | — | — |
| `401.bzip2-7B` (full DPC3) | 119.21 GiB | default / 16M | 225.19 MiB | 542.1x | 0.945 | 2,035.0 MiB/s | 24.0 MiB |
| `401.bzip2-7B` (full DPC3) | 119.21 GiB | max / 64M | 175.91 MiB | 693.9x | 0.738 | 1,333.5 MiB/s | 80.9 MiB |
| `619.lbm_s-3766B` (full DPC3) | 119.21 GiB | original `.xz` | 807.2 MiB | 151.2x | 3.386 | — | — |
| `619.lbm_s-3766B` (full DPC3) | 119.21 GiB | default / 256M | 9.49 MiB | 12,856.8x | 0.040 | 1,369.5 MiB/s | 286.7 MiB |
| `619.lbm_s-3766B` (full DPC3) | 119.21 GiB | max / 256M | 5.65 MiB | 21,621.8x | 0.024 | 1,984.4 MiB/s | 285.6 MiB |
| `602.gcc_s-2226B` (full DPC3) | 119.21 GiB | original `.xz` | 831.8 MiB | 146.8x | 3.489 | — | — |
| `602.gcc_s-2226B` (full DPC3) | 119.21 GiB | default / 256M | 46.91 MiB | 2,602.2x | 0.197 | 1,743.2 MiB/s | 290.2 MiB |
| `605.mcf_s-1644B` (full DPC3) | 119.21 GiB | original `.xz` | 1,010.5 MiB | 120.8x | 4.239 | — | — |
| `605.mcf_s-1644B` (full DPC3) | 119.21 GiB | default / 256M | 384.35 MiB | 317.6x | 1.612 | 1,893.1 MiB/s | 314.0 MiB |
| `471.omnetpp-188B` (full DPC3) | 119.21 GiB | original `.xz` | 1,000.6 MiB | 122.0x | 4.197 | — | — |
| `471.omnetpp-188B` (full DPC3) | 119.21 GiB | default / 256M | 510.55 MiB | 239.1x | 2.141 | 932.9 MiB/s | 296.6 MiB |

## Quickstart

### Offline compaction from `.xz`

```bash
# Default 16 MiB frames (low RSS ~24 MiB during 1T streaming decode)
xz -dc trace.champsimtrace.xz | tracezl compress - -o trace.tzl --preset default -t 8

# Archival 256 MiB frames for multi-GiB traces (higher ratio, ~285 MiB 1T decode RSS)
xz -dc trace.champsimtrace.xz | tracezl compress - -o trace.tzl --preset default -s 256M -t 8
```

### Streaming directly into ChampSim

```bash
tracezl decompress -c -q trace.tzl
```

`-c` writes the decompressed instruction stream to stdout and `-q` suppresses progress output on stderr, keeping the pipe clean for ChampSim. When writing to stdout (`-c`/`-o -`), decompression defaults to `-t 1` (file output defaults to `min(hw cores, 16)`) and sustains 750–2,300 MiB/s through the pipe depending on trace and frame size.

See [`contrib/CHAMPSIM_INTEGRATION.md`](contrib/CHAMPSIM_INTEGRATION.md) for the trace-reader patch and 64-core sweep guidance.

### Inspection, verification, and fast-forward

```bash
tracezl info -v trace.tzl
tracezl verify trace.tzl
tracezl decompress --skip-instructions 1000000 trace.tzl -o partial.trace
```

`--skip-instructions` uses the container's `SEEK_INDEX` for O(1) fast-forward instead of decoding from the beginning.

### Custom model training

```bash
tracezl train trace1.trace trace2.trace -o custom.model \
  --time 30 --min-decomp-mibs 500 -t 8
```

## Build

### Nix

```bash
nix build            # default package (includes tracezl train)
nix build .#runtime  # dynamically linked runtime (training disabled)
nix build .#static   # statically linked musl binary (training disabled)
nix flake check      # full flake validation
```

Developed and validated on **nixos-26.11**.

### Standalone CMake

```bash
cmake --preset release
cmake --build --preset release
```

The CMake build uses `FetchContent` to fetch **OpenZL 0.3.0** and **CLI11 v2.4.2** automatically when not preinstalled; no manual dependency setup is required.

## Architecture

`tracezl` is organized into four layers:

1. **CLI frontend** — `compress`, `decompress`, `info`, `verify`, and `train` commands, plus pipe and fast-forward options.
2. **TZL1 container** — self-contained framing, per-frame XXH32 checksums, stream-wide XXH64 checksum, embedded codec metadata, and the `SEEK_INDEX` table for instruction-level fast-forward.
3. **Fused predictor codec** — `!tracezl.fused`, combining the 2-way 16K PC cache, BTB/fallthrough/RAS control-flow model, per-PC stride predictor with stack tracker, and tournament branch predictor.
4. **OpenZL ACE model layer** — built-in universal multi-category model for the `default` preset, automatic fallback across OpenZL versions, and optional custom models produced by `tracezl train`.

Decompression is self-contained: a `.tzl` file carries all configuration and model metadata needed to reconstruct the original trace byte-for-byte.

## License

BSD-3-Clause. See [`LICENSE`](LICENSE).
