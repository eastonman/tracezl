# Architecture

`tracezl` compresses 64-byte ChampSim simulation traces by modeling microarchitectural redundancy before entropy coding. Rather than feeding opaque 64-byte structs to a byte-oriented LZ compressor, `tracezl` splits each frame through a stateful microarchitecture predictor codec (`!tracezl.fused`), compresses the six resulting typed streams with OpenZL 0.3.0, and wraps the frames in a self-contained `TZL1` container.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/architecture-dark.svg">
  <img src="assets/architecture-light.svg" alt="tracezl pipeline architecture: 64-byte ChampSim records through !tracezl.fused codec, OpenZL 0.3.0, and TZL1 container">
</picture>

---

## 1. Input Schema: 64-Byte ChampSim Record

Every ChampSim instruction record is a fixed 64-byte little-endian struct (`src/champsim_trace.h`):

| Offset | Size | Field | Type |
|---:|---:|---|---|
| `0` | 8 B | `ip` | `uint64_t` |
| `8` | 1 B | `is_branch` | `uint8_t` |
| `9` | 1 B | `branch_taken` | `uint8_t` |
| `10` | 2 B | `destination_registers[2]` | `uint8_t[2]` |
| `12` | 4 B | `source_registers[4]` | `uint8_t[4]` |
| `16` | 16 B | `destination_memory[2]` | `uint64_t[2]` |
| `32` | 32 B | `source_memory[4]` | `uint64_t[4]` |

`tracezl` is **unconditionally byte-exact lossless** for every `64 * N`-byte input, including non-boolean `is_branch` / `branch_taken` values, arbitrary register IDs, `0` or `UINT64_MAX` addresses, and empty (`N = 0`) streams.

---

## 2. Fused Microarchitecture Predictor Codec (`!tracezl.fused`)

Registered as OpenZL custom codec ID `204` (`src/fused_codec.cpp`), `!tracezl.fused` runs a deterministic single-pass predictor loop over each frame (all predictor state resets cleanly at frame boundaries so frames compress and decompress independently in parallel):

1. **2-way 16K PC Cache (`PcSet` + parallel `PcColdSet`)**
   - Packs `is_branch`, all 6 register operands, and a 6-bit non-zero memory-slot `mem_mask` into a single 64-bit `static_sig` keyed by `ip`.
   - On a PC cache hit, static instruction metadata disappears completely (only a 0 bit in `ctrl`).
   - Uses epoch-tagged `thread_local` scratch arenas for O(1) per-frame reset without zeroing tables.
2. **Control-Flow Predictor (BTB + Fallthrough + Call-Length-Learning RAS)**
   - Predicts the next instruction pointer from the previous instruction's taken target (BTB), learned fallthrough instruction length (`1..255` bytes), or a 16-entry O(1) circular Return Address Stack (RAS) that learns per-call-site instruction length on return misses.
   - Emits zigzag-encoded IP deltas (`ip - prev_ip`) only on control-flow mispredictions.
3. **Tournament Branch Predictor (`bimodal + gshare + 2-bit chooser`)**
   - Combines a per-PC 2-bit bimodal counter with a 12-bit global history `gshare` PHT and a 2-bit per-PC chooser, XORing `branch_taken` with the predicted bit.
   - Preserves non-zero `branch_taken` values even when `is_branch == 0` via a dedicated `ctrl` escape bit.
4. **Memory-Address Predictor (2-bit Hysteresis Stride + Stack Tracker)**
   - Tracks an approximate stack pointer (`approx_rsp`) for RSP-referencing instructions and maintains 2-bit confidence hysteresis per-PC stride predictors (`load0`/`store0` in the 2-way `PcColdSet`, secondary slots in a 4K direct-mapped table).
   - Only non-zero memory slots (indicated by `mem_mask`) emit zigzag residuals.

### Emitted Typed Streams

| Stream | Type | Contents |
|---|---|---|
| `0: ctrl` | `u8` | Per-instruction control flags (`bit 0`: PC miss, `bit 1`: IP miss, `bit 2`: non-branch `branch_taken`) |
| `1: pc_miss` | `u64` | Packed 64-bit `static_sig` emitted only on PC cache misses or signature changes |
| `2: ip` | `u64` | Zigzag-encoded `ip - prev_ip` emitted only on next-IP mispredictions |
| `3: branch` | `u8` | Predicted-XOR branch outcomes (plus escaped non-branch payloads) |
| `4: store_mem` | `u64` | Zigzag-encoded store-address residuals for active destination slots |
| `5: load_mem` | `u64` | Zigzag-encoded load-address residuals for active source slots |

The codec prepends an 8-byte wire header (`version`, `pc_sets_log2`, feature `flags`, `branch_mode`, `gshare_bits`, reserved zeros) inside each OpenZL frame so decompression never requires an external config file.

---

## 3. OpenZL 0.3.0 Presets & Universal ACE Model

`tracezl` pins OpenZL wire format version `27` (`kTracezlOpenzlFormatVersion`) across presets, custom models, and training (`src/presets.cpp`):

- **`--preset fast`**: Fixed lightweight numeric/Zstd-L6 graph for fast encoding.
- **`--preset default` (embedded universal ACE model)**: Embeds a **2.60 KiB** (2,660-byte) serialized OpenZL ACE graph (`src/builtin_models.cpp`) trained across seven diverse workload categories (`ai_bark`, `cloud_arizona`, `graph_bfs`, `specfp_bwaves`, `specint_bzip2`, `specint_gcc`, `specint_mcf`). The trained graph routes each stream through specialized multi-stage transforms:
  - `ctrl`: `transpose_split -> zstd`
  - `pc_miss`: `tokenize_numeric -> [zstd, transformer_numeric]`
  - `ip`: `tokenize_numeric -> [zstd, field_lz]`
  - `branch`: `zigzag -> zigzag -> entropy` (no Zstd)
  - `store_mem`: `tokenize_numeric -> [zstd, transpose_split -> zstd]`
  - `load_mem`: `tokenize_numeric -> [delta_int -> convert_serial_to_num8 -> transformer_numeric, field_lz]` (no Zstd)
  - If an incompatible OpenZL runtime rejects deserialization, `default` logs a warning and falls back to a hand-built selector graph.
- **`--preset max`**: Per-frame 9-way `ZL_GRAPH_BRUTE_FORCE` selector combining `Zstd L19`, `Numeric`, `TransformerNumeric`, `FieldLz`, `TransposeSplit -> Zstd L19`, `SparseNum -> Zstd L19`, `SparseNum -> TransposeSplit -> Zstd L19`, `Tokenize(sorted) -> DeltaInt -> Zstd L19`, and `Tokenize(unsorted) -> Zstd L19`. Ideal for offline archival compaction with large frames (`-s 64M` or `-s 256M`).

---

## 4. Container & Streaming Runtime

Compressed frames are wrapped in the self-contained **`TZL1` v1** binary container (`src/container.cpp`), documented in full in [`docs/FORMAT.md`](FORMAT.md):

- **Three-level integrity:** Header XXH32, per-frame XXH32 (seeded with `frame_index` to detect reordering or deletion), `SEEK_INDEX` XXH32, EOS trailer XXH32, and stream-wide XXH64 over all uncompressed bytes.
- **Bounded-memory streaming:** Single-threaded streaming (`decompress -c`, default `-t 1`) reuses a single decode buffer sized to `max_frame_uncomp_bytes` (`~1.1x` frame size peak RSS). Multi-threaded paths enforce a 4 GiB in-flight byte budget and decode strictly into pre-bounded buffers sized from validated container headers.
- **Fast-forward (`--skip-instructions`):** Seekable files read the trailing 36-byte `EOS` trailer and `SEEK_INDEX` to jump directly to the target frame without decoding skipped frames; non-seekable streams (stdin/FIFOs) automatically fall back to sequential skip.
- **Atomic output & pipe safety:** Regular output files are created exclusively (`O_CREAT | O_EXCL | O_NOFOLLOW`) and atomically renamed into place on commit; `/dev/null`, FIFOs, and stdout (`-c` / `-o -`) stream directly with clean `SIGPIPE` (`exit 141`) propagation.

---

## See Also

- [TZL1 Container Specification](FORMAT.md) -- Wire byte layout, checksums, and compatibility promise
- [Benchmarks](BENCHMARKS.md) -- Full 119 GiB DPC3 traces, 16 MiB corpus, and frame-size scaling
- [ChampSim Integration](CHAMPSIM_INTEGRATION.md) -- One-branch trace reader patch and 64-core sweep guidance
