#!/usr/bin/env bash
# Benchmark: gshare-enabled tracezl on real traces
# Reports compression ratio, throughput, and training time.
# Usage: ./test/benchmark_gshare.sh <tracezl_binary> [trace_xz_path] [subset_mb]
set -euo pipefail

TRACEZL="${1:?Usage: $0 <tracezl_binary> [trace_xz_path] [subset_mb]}"
TRACE_XZ="${2:-/nfs/share/manyang/champsim_traces/dpc3/speccpu/401.bzip2-7B.champsimtrace.xz}"
SUBSET_MB="${3:-10}"

TMPDIR=$(mktemp -d)
trap 'rm -rf "$TMPDIR"' EXIT

TRACE_NAME=$(basename "$TRACE_XZ" .champsimtrace.xz)
SUBSET_BYTES=$((SUBSET_MB * 1024 * 1024))

echo "=== Gshare Benchmark ==="
echo "Trace: $TRACE_NAME"
echo "Subset: ${SUBSET_MB}MB"

# Extract subset (use dd to avoid SIGPIPE from head)
echo "Extracting ${SUBSET_MB}MB subset..."
xz -dc "$TRACE_XZ" | dd bs=65536 count=$((SUBSET_BYTES / 65536)) of="$TMPDIR/subset.trace" 2>/dev/null || true
ACTUAL_SIZE=$(stat -c%s "$TMPDIR/subset.trace")
# Align to record boundary (64 bytes)
ALIGNED=$(( (ACTUAL_SIZE / 64) * 64 ))
if [ "$ALIGNED" -ne "$ACTUAL_SIZE" ]; then
    truncate -s "$ALIGNED" "$TMPDIR/subset.trace"
    ACTUAL_SIZE=$ALIGNED
fi
NUM_INSTRS=$((ACTUAL_SIZE / 64))
echo "Actual subset: ${ACTUAL_SIZE} bytes (${NUM_INSTRS} instructions)"

# Train with grid search
echo ""
echo "--- Training (gshare, grid search) ---"
TRAIN_START=$(date +%s%N)
"$TRACEZL" train "$TMPDIR/subset.trace" "$TMPDIR/gshare.config" -t 4 2>&1 | grep -E "(history_bits|Selected|Training complete)"
TRAIN_END=$(date +%s%N)
TRAIN_MS=$(( (TRAIN_END - TRAIN_START) / 1000000 ))

# Compress
echo ""
echo "--- Compression ---"
COMP_START=$(date +%s%N)
"$TRACEZL" compress "$TMPDIR/subset.trace" "$TMPDIR/compressed.zl" "$TMPDIR/gshare.config" -t 1 2>&1 | grep -E "(Ratio|Compressed)"
COMP_END=$(date +%s%N)
COMP_MS=$(( (COMP_END - COMP_START) / 1000000 ))
COMP_SIZE=$(stat -c%s "$TMPDIR/compressed.zl")

# Decompress
echo ""
echo "--- Decompression ---"
DECOMP_START=$(date +%s%N)
"$TRACEZL" decompress "$TMPDIR/compressed.zl" "$TMPDIR/restored.trace" "$TMPDIR/gshare.config" -t 1 2>&1 | grep -E "(Recovered|complete)"
DECOMP_END=$(date +%s%N)
DECOMP_MS=$(( (DECOMP_END - DECOMP_START) / 1000000 ))

# Verify
echo ""
echo "--- Verification ---"
if cmp -s "$TMPDIR/subset.trace" "$TMPDIR/restored.trace"; then
    echo "Round-trip: PASS"
else
    echo "Round-trip: FAIL"
    exit 1
fi

# Compute metrics
RATIO=$(echo "scale=2; $ACTUAL_SIZE / $COMP_SIZE" | bc)
if [ "$COMP_MS" -gt 0 ]; then
    COMP_SPEED=$(echo "scale=1; $ACTUAL_SIZE / 1048576 * 1000 / $COMP_MS" | bc)
else
    COMP_SPEED="N/A"
fi
if [ "$DECOMP_MS" -gt 0 ]; then
    DECOMP_SPEED=$(echo "scale=1; $ACTUAL_SIZE / 1048576 * 1000 / $DECOMP_MS" | bc)
else
    DECOMP_SPEED="N/A"
fi

# Compare with generic codecs
echo ""
echo "--- Generic Codec Comparison ---"
for codec in zstd gzip xz; do
    if command -v "$codec" >/dev/null 2>&1; then
        CODEC_START=$(date +%s%N)
        case "$codec" in
            zstd) "$codec" -9 -q "$TMPDIR/subset.trace" -o "$TMPDIR/subset.${codec}" 2>/dev/null ;;
            gzip) "$codec" -9 -c "$TMPDIR/subset.trace" > "$TMPDIR/subset.${codec}" 2>/dev/null ;;
            xz)   "$codec" -6 -c "$TMPDIR/subset.trace" > "$TMPDIR/subset.${codec}" 2>/dev/null ;;
        esac
        CODEC_END=$(date +%s%N)
        CODEC_MS=$(( (CODEC_END - CODEC_START) / 1000000 ))
        CODEC_SIZE=$(stat -c%s "$TMPDIR/subset.${codec}")
        CODEC_RATIO=$(echo "scale=2; $ACTUAL_SIZE / $CODEC_SIZE" | bc)
        echo "  $codec: ${CODEC_RATIO}x (${CODEC_SIZE} bytes, ${CODEC_MS}ms)"
    fi
done

# Summary
echo ""
echo "=========================================="
echo "  BENCHMARK RESULTS"
echo "=========================================="
echo "Trace:            $TRACE_NAME"
echo "Subset size:      ${ACTUAL_SIZE} bytes (${NUM_INSTRS} instructions)"
echo ""
echo "tracezl (gshare):"
echo "  Compression ratio:  ${RATIO}x"
echo "  Compressed size:    ${COMP_SIZE} bytes"
echo "  Compress speed:     ${COMP_SPEED} MB/s"
echo "  Decompress speed:   ${DECOMP_SPEED} MB/s"
echo "  Training time:      ${TRAIN_MS}ms"
echo "  Round-trip:          PASS"
echo "=========================================="
