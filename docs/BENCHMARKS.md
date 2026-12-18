# Benchmarks

All measurements below were collected on Linux x86-64 using release builds of `tracezl` v1.0.0 (`OpenZL 0.3.0`, pinned wire format version `27`). Every compressed output passed byte-exact verification (`tracezl verify` and/or SHA-256 round-trip check).

---

## 1. Full 119.21 GiB DPC3 Traces vs. Original `.xz`

Each trace is a complete, un-truncated DPC3 SPEC CPU trace (`2,000,000,000` instructions, `119.21 GiB` raw) streamed directly from its original `.champsimtrace.xz` archive (`xz -dc ... | tracezl compress - -o ... -t 16`). Decompression speed and peak RSS are measured single-threaded (`taskset -c 0 tracezl decompress -c -q`) through stdout.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/full_traces_dpc3-dark.svg">
  <img src="assets/full_traces_dpc3-light.svg" alt="Full 119.21 GiB DPC3 traces: compressed archive size vs original xz">
</picture>

| Full Trace (119.21 GiB raw) | Original `.xz` (Ratio) | Preset / Frame | `.tzl` Size | Ratio | bits/instr | vs. `.xz` | 1T Pipe Decomp | 1T Peak RSS |
|---|---:|---|---:|---:|---:|---:|---:|---:|
| `619.lbm_s-3766B` | 807.2 MiB (151.2x) | `default / 256M` | 9.49 MiB | 12,856.8x | 0.040 | **85.0x smaller** | 1,369.5 MiB/s | 286.7 MiB |
| `619.lbm_s-3766B` | 807.2 MiB (151.2x) | `max / 256M` | **5.65 MiB** | **21,621.8x** | **0.024** | **143.0x smaller** | **1,984.4 MiB/s** | 285.6 MiB |
| `602.gcc_s-2226B` | 831.8 MiB (146.8x) | `default / 256M` | **46.91 MiB** | **2,602.2x** | 0.197 | **17.7x smaller** | **1,743.2 MiB/s** | 290.2 MiB |
| `603.bwaves_s-1080B` | 37.79 MiB (3,230.6x) | `default / 256M` | 25.28 MiB | 4,828.0x | 0.106 | **1.49x smaller** | 1,586.0 MiB/s | 285.4 MiB |
| `603.bwaves_s-1080B` | 37.79 MiB (3,230.6x) | `max / 256M` | **9.84 MiB** | **12,403.5x** | **0.041** | **3.84x smaller** | **2,300.9 MiB/s** | 282.6 MiB |
| `401.bzip2-7B` | 630.15 MiB (193.7x) | `default / 16M` | 225.19 MiB | 542.1x | 0.945 | **2.80x smaller** | 2,035.0 MiB/s | 24.0 MiB |
| `401.bzip2-7B` | 630.15 MiB (193.7x) | `default / 256M` | 207.01 MiB | 589.7x | 0.868 | **3.04x smaller** | 1,752.2 MiB/s | 301.1 MiB |
| `401.bzip2-7B` | 630.15 MiB (193.7x) | `max / 64M` | **175.91 MiB** | **693.9x** | 0.738 | **3.58x smaller** | 1,333.5 MiB/s | 80.9 MiB |
| `605.mcf_s-1644B` | 1,010.5 MiB (120.8x) | `default / 256M` | **384.35 MiB** | **317.6x** | 1.612 | **2.63x smaller** | **1,893.1 MiB/s** | 314.0 MiB |
| `471.omnetpp-188B` | 1,000.6 MiB (122.0x) | `default / 256M` | **510.55 MiB** | **239.1x** | 2.141 | **1.96x smaller** | 932.9 MiB/s | 296.6 MiB |

---

## 2. Seven-Category 16 MiB Corpus (`tracezl` vs. `xz` / `zstd` / `lz4`)

Methodology:
- **Corpus:** 7 representative workloads (`ai_bark`, `specint_gcc`, `graph_bfs`, `specfp_bwaves`, `cloud_arizona`, `specint_bzip2`, `specint_mcf`), 16 MiB each (`262,144` instructions).
- **`tracezl`:** 4 MiB frames, single thread pinned to core 0 (`taskset -c 0`), full `TZL1` container with `SEEK_INDEX`; decompression measured end-to-end through `decompress -c -q`.
- **Baselines:** Single thread pinned to core 0 (`xz -6`, `zstd -15`, `zstd -3`, `lz4 -1`).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/hero_16m_bpi-dark.svg">
  <img src="assets/hero_16m_bpi-light.svg" alt="tracezl vs xz -6 compression efficiency in bits per instruction across 7 workloads">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/tradeoff_16m-dark.svg">
  <img src="assets/tradeoff_16m-light.svg" alt="Speed vs size trade-off across 7 workloads for tracezl, xz, zstd, and lz4">
</picture>

| Trace | Tool | Comp (B) | Ratio | bits/instr | Comp 1T (MiB/s) | Decomp 1T (MiB/s) |
|---|---|---:|---:|---:|---:|---:|
| `ai_bark` | `tracezl fast` | 13,159 | 1,274.96x | 0.402 | 295.1 | 826.6 |
| `ai_bark` | `tracezl default` | 8,457 | 1,983.83x | 0.258 | 440.7 | 827.5 |
| `ai_bark` | `tracezl max` | 7,854 | 2,136.14x | 0.240 | 94.1 | 847.3 |
| `ai_bark` | `xz -6` | 39,488 | 424.87x | 1.205 | 6.5 | 1,157.6 |
| `ai_bark` | `zstd -15` | 77,371 | 216.84x | 2.361 | 209.1 | 1,883.1 |
| `ai_bark` | `zstd -3` | 103,531 | 162.05x | 3.160 | 728.9 | 2,701.2 |
| `ai_bark` | `lz4 -1` | 774,530 | 21.66x | 23.637 | 1,062.4 | 1,322.1 |
| `specint_gcc` | `tracezl fast` | 14,411 | 1,164.20x | 0.440 | 529.1 | 760.4 |
| `specint_gcc` | `tracezl default` | 8,814 | 1,903.47x | 0.269 | 528.0 | 853.6 |
| `specint_gcc` | `tracezl max` | 8,100 | 2,071.26x | 0.247 | 61.6 | 832.7 |
| `specint_gcc` | `xz -6` | 54,820 | 306.04x | 1.673 | 5.8 | 1,039.9 |
| `specint_gcc` | `zstd -15` | 108,964 | 153.97x | 3.325 | 111.7 | 2,284.5 |
| `specint_gcc` | `zstd -3` | 124,569 | 134.68x | 3.802 | 701.0 | 2,248.9 |
| `specint_gcc` | `lz4 -1` | 460,910 | 36.40x | 14.066 | 1,143.4 | 1,589.8 |
| `graph_bfs` | `tracezl fast` | 24,955 | 672.30x | 0.762 | 452.6 | 786.5 |
| `graph_bfs` | `tracezl default` | 18,774 | 893.64x | 0.573 | 478.5 | 808.5 |
| `graph_bfs` | `tracezl max` | 16,049 | 1,045.37x | 0.490 | 33.5 | 784.4 |
| `graph_bfs` | `xz -6` | 100,968 | 166.16x | 3.081 | 5.0 | 941.0 |
| `graph_bfs` | `zstd -15` | 185,339 | 90.52x | 5.656 | 98.7 | 1,968.8 |
| `graph_bfs` | `zstd -3` | 239,629 | 70.01x | 7.313 | 663.7 | 2,228.0 |
| `graph_bfs` | `lz4 -1` | 614,768 | 27.29x | 18.761 | 1,123.9 | 1,528.6 |
| `specfp_bwaves` | `tracezl fast` | 27,354 | 613.34x | 0.835 | 451.0 | 789.0 |
| `specfp_bwaves` | `tracezl default` | 21,346 | 785.97x | 0.651 | 456.5 | 814.3 |
| `specfp_bwaves` | `tracezl max` | 19,208 | 873.45x | 0.586 | 41.6 | 774.8 |
| `specfp_bwaves` | `xz -6` | 28,484 | 589.00x | 0.869 | 7.8 | 1,270.7 |
| `specfp_bwaves` | `zstd -15` | 50,423 | 332.73x | 1.539 | 118.3 | 2,472.3 |
| `specfp_bwaves` | `zstd -3` | 74,319 | 225.75x | 2.268 | 788.7 | 2,807.3 |
| `specfp_bwaves` | `lz4 -1` | 595,877 | 28.16x | 18.185 | 1,150.0 | 1,581.7 |
| `cloud_arizona` | `tracezl fast` | 40,323 | 416.07x | 1.231 | 438.6 | 788.6 |
| `cloud_arizona` | `tracezl default` | 30,960 | 541.90x | 0.945 | 422.0 | 800.6 |
| `cloud_arizona` | `tracezl max` | 29,169 | 575.17x | 0.890 | 22.5 | 735.7 |
| `cloud_arizona` | `xz -6` | 49,288 | 340.39x | 1.504 | 6.9 | 1,200.1 |
| `cloud_arizona` | `zstd -15` | 64,620 | 259.63x | 1.972 | 138.0 | 2,029.9 |
| `cloud_arizona` | `zstd -3` | 95,781 | 175.16x | 2.923 | 723.6 | 2,566.5 |
| `cloud_arizona` | `lz4 -1` | 640,967 | 26.17x | 19.561 | 1,074.3 | 1,442.2 |
| `specint_bzip2` | `tracezl fast` | 50,265 | 333.78x | 1.534 | 420.1 | 793.6 |
| `specint_bzip2` | `tracezl default` | 40,089 | 418.50x | 1.223 | 391.4 | 795.0 |
| `specint_bzip2` | `tracezl max` | 37,597 | 446.24x | 1.147 | 11.7 | 816.5 |
| `specint_bzip2` | `xz -6` | 103,912 | 161.46x | 3.171 | 6.5 | 1,011.6 |
| `specint_bzip2` | `zstd -15` | 144,293 | 116.27x | 4.403 | 104.3 | 2,356.5 |
| `specint_bzip2` | `zstd -3` | 188,302 | 89.10x | 5.747 | 685.3 | 2,594.2 |
| `specint_bzip2` | `lz4 -1` | 825,541 | 20.32x | 25.194 | 997.9 | 1,527.8 |
| `specint_mcf` | `tracezl fast` | 101,010 | 166.09x | 3.083 | 378.0 | 748.9 |
| `specint_mcf` | `tracezl default` | 93,465 | 179.50x | 2.852 | 355.4 | 822.5 |
| `specint_mcf` | `tracezl max` | 84,007 | 199.71x | 2.564 | 9.0 | 728.6 |
| `specint_mcf` | `xz -6` | 139,216 | 120.51x | 4.249 | 6.6 | 989.0 |
| `specint_mcf` | `zstd -15` | 153,391 | 109.38x | 4.681 | 80.6 | 2,218.5 |
| `specint_mcf` | `zstd -3` | 228,104 | 73.55x | 6.961 | 671.1 | 2,380.4 |
| `specint_mcf` | `lz4 -1` | 892,283 | 18.80x | 27.230 | 959.3 | 1,449.8 |

### 100 MiB `train.trace` (64 MiB frames)

| Preset | Comp (B) | Ratio | bits/instr | 1T Pipe Decomp |
|---|---:|---:|---:|---:|
| `fast` | 81,446 | 1,287.45x | 0.398 | 990.4 MiB/s |
| `default` | 68,835 | 1,523.32x | 0.336 | 1,110.6 MiB/s |
| `max` | 44,507 | 2,355.98x | 0.217 | 1,031.9 MiB/s |

For reference, `xz -6` reaches **178x** on the same 100 MiB trace.

---

## 3. Frame-Size Scaling (`4M` to `512M`)

Larger frames amortize per-frame predictor warm-up and container metadata across more instructions while increasing single-threaded decoder RSS linearly (`~1.1x` frame size).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/framesize_scaling-dark.svg">
  <img src="assets/framesize_scaling-light.svg" alt="Frame-size scaling from 4 MiB to 512 MiB: bits per instruction vs decoder peak RSS">
</picture>

| Trace | Raw Size | Preset / Frame | Compressed | Ratio | bits/instr | 1T Pipe Decomp | 1T Peak RSS |
|---|---:|---|---:|---:|---:|---:|---:|
| `test.trace` | 500 MiB | `default / 4M` | 740.3 KiB | 708.2x | 0.723 | 2,078.5 MiB/s | 9.0 MiB |
| `test.trace` | 500 MiB | `default / 16M` | 384.7 KiB | 1,362.9x | 0.376 | 1,921.3 MiB/s | 21.0 MiB |
| `test.trace` | 500 MiB | `default / 64M` | 280.6 KiB | 1,868.6x | 0.274 | 1,654.1 MiB/s | 75.0 MiB |
| `test.trace` | 500 MiB | `default / 128M` | 249.5 KiB | 2,052.5x | 0.249 | 1,626.7 MiB/s | 144.0 MiB |
| `test.trace` | 500 MiB | `default / 256M` | 233.7 KiB | 2,191.2x | 0.234 | 1,271.8 MiB/s | 282.5 MiB |
| `test.trace` | 500 MiB | `default / 512M` | 219.7 KiB | 2,330.9x | 0.220 | 922.1 MiB/s | 545.6 MiB |
| `test.trace` | 500 MiB | `max / 4M` | 615.0 KiB | 852.5x | 0.601 | 2,158.6 MiB/s | 9.0 MiB |
| `test.trace` | 500 MiB | `max / 16M` | 249.2 KiB | 2,104.0x | 0.243 | 2,079.5 MiB/s | 21.0 MiB |
| `test.trace` | 500 MiB | `max / 64M` | 142.4 KiB | 3,682.9x | 0.139 | 1,855.3 MiB/s | 75.0 MiB |
| `test.trace` | 500 MiB | `max / 128M` | 113.8 KiB | 4,498.8x | 0.114 | 1,609.6 MiB/s | 145.9 MiB |
| `test.trace` | 500 MiB | `max / 256M` | 100.0 KiB | 5,122.2x | 0.100 | 1,280.4 MiB/s | 282.5 MiB |
| `test.trace` | 500 MiB | `max / 512M` | **83.9 KiB** | **6,101.8x** | **0.084** | 896.1 MiB/s | 539.5 MiB |
| `603.bwaves_s-1080B` | 119.21 GiB | `default / 4M` | 174.35 MiB | 700.1x | 0.731 | 2,403.8 MiB/s | 12.0 MiB |
| `603.bwaves_s-1080B` | 119.21 GiB | `default / 16M` | 87.66 MiB | 1,392.6x | 0.368 | 2,280.0 MiB/s | 24.0 MiB |
| `603.bwaves_s-1080B` | 119.21 GiB | `default / 64M` | 46.58 MiB | 2,620.6x | 0.195 | 1,606.4 MiB/s | 75.0 MiB |
| `603.bwaves_s-1080B` | 119.21 GiB | `max / 64M` | 30.00 MiB | 4,069.7x | 0.126 | 2,261.5 MiB/s | 75.0 MiB |
| `603.bwaves_s-1080B` | 119.21 GiB | `default / 256M` | 25.28 MiB | 4,828.0x | 0.106 | 1,586.0 MiB/s | 285.4 MiB |
| `603.bwaves_s-1080B` | 119.21 GiB | `max / 256M` | **9.84 MiB** | **12,403.5x** | **0.041** | 2,300.9 MiB/s | 282.6 MiB |

---

## 4. Reproducing Benchmarks & Regenerating Charts

```bash
# Run the reproducible benchmark harness on a directory of traces
python3 bench/run_bench.py --help

# Regenerate all paired light/dark SVG charts in docs/assets/
python3 bench/plot.py

# Verify committed SVG assets match bench/results/benchmarks.json
python3 bench/plot.py --check
```
