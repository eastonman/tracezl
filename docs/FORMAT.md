# TZL1 Container Format Specification (v1)

This document specifies the frozen `TZL1` v1 binary container format produced by `tracezl` v1.0.0+. All multi-byte integers are unsigned and encoded in **little-endian** byte order.

## Compatibility Promise

`tracezl` 1.x guarantees backward-compatible decoding of every valid `TZL1` v1 archive created by `tracezl` 1.0.0 and later. Backward compatibility is enforced continuously in CI against committed fixtures in [`test/golden/`](../test/golden/).

---

## Stream Layout

```text
[StreamHeader: 24 B]
[DataFrame (0x01) | SkippableRecord (0x80..0xFE)] * N
[Optional SeekIndex (0x82)]
[EosTrailer (0xFF): 36 B]
```

## 1. Stream Header (24 Bytes)

| Offset | Size | Field | Value / Constraint |
|---:|---:|---|---|
| `0` | 4 B | `magic` | ASCII `"TZL1"` (`0x54 0x5A 0x4C 0x31`) |
| `4` | 2 B | `version` | `1` (`kFormatVersion`) |
| `6` | 2 B | `header_len` | `24` (`kMinHeaderLength`) |
| `8` | 2 B | `schema_id` | `1` (ChampSim standard 64-byte record) |
| `10` | 2 B | `record_size` | `64` (bytes per instruction record) |
| `12` | 4 B | `flags` | Bit `0`: per-frame XXH32 enabled; Bit `1`: stream XXH64 enabled; bits `2..31` must be `0` |
| `16` | 4 B | `max_frame_uncomp_bytes` | Multiple of `record_size`, `1..536,870,912` (512 MiB hard cap) |
| `20` | 4 B | `header_checksum` | `XXH32(header[0..20), seed=0)` |

---

## 2. Record Envelope

Every record following the stream header begins with an 8-byte prefix:

| Offset | Size | Field | Description |
|---:|---:|---|---|
| `0` | 1 B | `record_type` | `0x01` = `DATA_FRAME`, `0x80..0xFE` = skippable (`0x81` metadata KV, `0x82` `SEEK_INDEX`), `0xFF` = `EOS_TRAILER` |
| `1` | 1 B | `record_flags` | Must be `0` |
| `2` | 2 B | `reserved` | Must be `0` |
| `4` | 4 B | `payload_len` / `word` | Payload byte length (for `DATA_FRAME` and skippable records) or `total_frames` (for `EOS_TRAILER`) |

---

## 3. `DATA_FRAME` Record (`record_type = 0x01`)

`payload_len` is `8 + compressed_len` (`payload_len >= 8`).

| Offset | Size | Field | Description |
|---:|---:|---|---|
| `0` | 8 B | prefix | `record_type=0x01`, `flags=0`, `reserved=0`, `payload_len` |
| `8` | 4 B | `uncomp_instrs` | Number of uncompressed instructions (`uncomp_instrs * record_size <= max_frame_uncomp_bytes`) |
| `12` | 4 B | `frame_checksum` | If frame checksum flag is set: `XXH32(le32(uncomp_instrs) || openzl_frame, seed=frame_index)`. Otherwise `0`. |
| `16` | `compressed_len` | `openzl_frame` | Self-describing OpenZL frame (format version `27`) |

Seeding each frame's `XXH32` with its 0-based `frame_index` detects dropped, duplicated, or reordered frames during both sequential verification and random-access seeking.

---

## 4. `SEEK_INDEX` Record (`record_type = 0x82`)

An optional skippable record written immediately before `EOS_TRAILER` when the index fits within the per-frame skippable cap (64 MiB). `payload_len = 8 + 16 * entry_count + 4`.

| Offset | Size | Field | Description |
|---:|---:|---|---|
| `0` | 8 B | prefix | `record_type=0x82`, `flags=0`, `reserved=0`, `payload_len` |
| `8` | 4 B | `entry_count` | Must equal `total_frames` |
| `12` | 4 B | `reserved` | Must be `0` |
| `16` | `16 * N` | `entries[N]` | Per-frame `{ file_offset (u64), record_bytes (u32), uncomp_instrs (u32) }` |
| `16 + 16*N` | 4 B | `index_checksum` | `XXH32(payload[0 .. payload_len-4), seed=0)` |

Both `tracezl info` (random access) and `tracezl verify` (sequential stream) verify the `SEEK_INDEX` layout, entry bounds, instruction sum, and `XXH32` checksum.

---

## 5. `EOS_TRAILER` Record (`record_type = 0xFF`, 36 Bytes)

Fixed-size trailing record enabling constant-time inspection by reading the final 36 bytes of a seekable file.

| Offset | Size | Field | Description |
|---:|---:|---|---|
| `0` | 4 B | prefix | `record_type=0xFF`, `flags=0`, `reserved=0` |
| `4` | 4 B | `total_frames` | Total number of `DATA_FRAME` records |
| `8` | 8 B | `total_uncomp_instrs` | Sum of `uncomp_instrs` across all frames |
| `16` | 8 B | `stream_checksum` | If stream checksum flag is set: `XXH64(all uncompressed bytes, seed=0)`. Otherwise `0`. |
| `24` | 4 B | `seek_index_total_bytes` | Total byte length (including 8-byte prefix) of the immediately preceding `SEEK_INDEX` record, or `0` if absent |
| `28` | 4 B | `trailer_checksum` | `XXH32(trailer[0..28), seed=0)` |
| `32` | 4 B | `end_magic` | ASCII `"TZLE"` (`0x54 0x5A 0x4C 0x45`) |

---

## See Also

- [Architecture](ARCHITECTURE.md) -- `!tracezl.fused` predictors, OpenZL ACE graph, and threading model
- [Benchmarks](BENCHMARKS.md) -- Full corpus measurements and frame-size scaling
- [ChampSim Integration](CHAMPSIM_INTEGRATION.md) -- Streaming `.tzl` into ChampSim and 64-core sweep guidance
