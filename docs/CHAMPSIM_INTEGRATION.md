# Streaming `.tzl` Traces into ChampSim

ChampSim already reads compressed traces by piping a decompressor into the trace reader with `popen(..., "r")`. `.tzl` support is therefore a one-branch extension: no binary format change, no build-system change, and no change to warmup or scheduling semantics.

The trace reader consumes an ordinary instruction stream on stdout; it does not care whether the bytes were produced by `xz -dc`, `gzip -dc`, `zstdcat`, or `tracezl decompress -c -q`.

## 1. Patch the trace reader

Apply the following hunk to `src/tracereader.cc`, next to the existing `xz` / `gz` / `zst` command selection.

```diff
--- a/src/tracereader.cc
+++ b/src/tracereader.cc
@@
   else if (fname.substr(fname.size() - 3) == "zst")
     command = "zstdcat " + fname;
+  else if (fname.substr(fname.size() - 3) == "tzl")
+    command = "tracezl decompress -c -q " + fname;
```

`-c` writes the decompressed trace to stdout and `-q` suppresses progress output on stderr, keeping the pipe clean. The reader still owns the `FILE*` returned by `popen` and closes it with `pclose` as before.

If your ChampSim revision centralizes stream creation in a helper rather than inline in `input_tracereader`, add the same `.tzl` branch at that dispatch point. The stream contract is unchanged: a sequential, uncompressed instruction stream.

Usage:

```bash
./champsim --warmup-instructions 10000000 --simulation-instructions 50000000 \
  trace.tzl
```

Any `.tzl` path is recognized purely by extension, matching the existing compressed-trace convention. No trace header or metadata is injected into the simulated instruction stream.

## 2. Interaction with `-w` and 64-core sweeps

ChampSim's warmup option is handled at the simulation layer: warmup instructions are read and modeled before the measurement window starts. Because `tracezl decompress -c` is a streaming pipe, warmup and simulation both pull from one sequential decoder without materializing the full trace. Per-process decoder RSS scales linearly with the archive's frame size (`~1.1x` frame size: `~24 MiB` at the default `-s 16M` frame size, or `~285 MiB` for `-s 256M` archival frames — choose `-s 16M` or `-s 64M` for memory-constrained 64-core sweeps).

`tracezl decompress -c` defaults to `-t 1`:

- Single-threaded pipe decompression sustains **~750–2,300 MiB/s** on a single core depending on trace complexity and frame size (well above ChampSim's consumption rate).
- Each ChampSim instance spawns one decoder process that consumes one core at most, and only while the reader is behind the pipe.
- Because ChampSim's instruction-processing rate is far below the decoder's throughput, the decoder blocks on the pipe most of the time. Under a 64-core sweep, 64 decoders do not saturate the machine or steal cores from simulation threads.

For 64-core sweeps, leave `-t` at its default. Do not pass a higher `-t` per worker: that would multiply decoder threads by the number of parallel ChampSim processes without improving the already non-bottlenecked reader.

Example sweep entry:

```bash
# One core per simulation, one decoder thread per trace stream.
./champsim -w 10000000 trace_${CORE}.tzl &
```

If a sweep is CPU-bound on decompression (unusual for ChampSim), measure first rather than blindly raising `-t`; the default single-thread decoder is intentionally conservative for oversubscribed runs.

## 3. Offline compaction of existing archives

Existing `.champsimtrace.xz` archives can be compacted to `.tzl` offline, outside the simulation loop:

```bash
xz -dc trace.champsimtrace.xz | tracezl compress - -o trace.tzl --preset max -t 8
```

The input archive is streamed through the `xz` decoder into `tracezl`, so no intermediate uncompressed file is written. `--preset max` trades offline compression time for smaller trace files; `-t 8` is appropriate for the conversion host and does not affect runtime decompression behavior.

Validate each converted trace before adding it to a sweep:

```bash
tracezl verify trace.tzl && tracezl info trace.tzl
```

`verify` checks all container, per-frame, seek-index, and stream checksums; `info` reports container version, schema, frame/instruction counts, compressed/uncompressed size, ratio, stream XXH64, and seek-index presence (add `-v` for the per-frame seek table). A trace that passes both can be used directly with the patched reader. Keep the original `.xz` files until a sweep has completed successfully with the `.tzl` replacements, so conversion is reversible.

---

## See Also

- [Architecture](ARCHITECTURE.md) -- `!tracezl.fused` predictors, OpenZL ACE graph, and threading model
- [TZL1 Container Specification](FORMAT.md) -- Binary layout, checksums, and compatibility promise
- [Benchmarks](BENCHMARKS.md) -- Full 119 GiB DPC3 traces, 16 MiB corpus, and frame-size scaling
