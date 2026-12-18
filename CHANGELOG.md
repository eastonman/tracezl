# Changelog

All notable changes to `tracezl` are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.0.0] - 2026-12-18

### Added
- **Fused microarchitecture predictor codec (`!tracezl.fused`, codec ID 204):** 2-way 16K PC cache, BTB + fallthrough + call-length-learning O(1) circular RAS, 2-bit hysteresis per-PC memory stride predictor with stack tracker, and bimodal + gshare tournament branch predictor.
- **Built-in universal presets (`--preset fast | default | max`):** `default` embeds a 2.60 KiB universal 7-category OpenZL ACE model; `max` runs a 9-way per-frame selector including `SparseNum`, sorted/unsorted `Tokenize`, and `Zstd L19`.
- **Self-contained `TZL1` v1 streaming container:** per-frame XXH32 checksums (seeded by frame index), stream-wide XXH64 checksum, `SEEK_INDEX` (`0x82`) for `--skip-instructions` fast-forward, and archival frame sizes up to 512 MiB (default `-s 16M`).
- **Production CLI & I/O:** `compress`, `decompress`, `verify`, `info [-v]`, and `train` subcommands with stdin/stdout piping (`-c`/`-q`), `SIGPIPE` (`exit 141`) handling, atomic regular-file replacement, and direct `/dev/null`/FIFO output.
- **Packaging & quality controls:** OpenZL `0.3.0` (pinned wire format version `27`), Nix flake on `nixos-26.11` with `.#default`, `.#runtime`, and `.#static` (musl statically linked Linux x86-64 binary), standalone CMake `FetchContent`, golden backward-compatibility fixtures, ASan/UBSan CI, Dependabot, and `zizmor` workflow security checks.

### Changed
- Upgraded from OpenZL `0.1.0` to `0.3.0` and replaced sidecar config decompression with self-contained `TZL1` streams.
- Replaced single-field legacy `gshare` pipeline with `!tracezl.fused` as the default codec (legacy gshare decoding remains supported).
