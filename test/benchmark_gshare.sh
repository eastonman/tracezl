#!/usr/bin/env bash
# Benchmark: baseline tracezl vs gshare-enabled tracezl on real traces.
# Reports compression ratio, throughput, and training time for both modes.
# Usage: ./test/benchmark_gshare.sh <tracezl_binary> [trace_xz_path] [subset_mb]
set -euo pipefail

TRACEZL="${1:?Usage: $0 <tracezl_binary> [trace_xz_path] [subset_mb]}"
TRACE_XZ="${2:-/nfs/share/manyang/champsim_traces/dpc3/speccpu/401.bzip2-7B.champsimtrace.xz}"
SUBSET_MB="${3:-10}"

TMPDIR=$(mktemp -d)
trap 'rm -rf "$TMPDIR"' EXIT

TRACE_NAME=$(basename "$TRACE_XZ" .champsimtrace.xz)
SUBSET_BYTES=$((SUBSET_MB * 1024 * 1024))

echo "=== Baseline vs Gshare Benchmark ==="
echo "Trace: $TRACE_NAME"
echo "Subset: ${SUBSET_MB}MB"

# Extract subset (use dd to avoid SIGPIPE)
echo "Extracting subset..."
xz -dc "$TRACE_XZ" | dd bs=65536 count=$((SUBSET_BYTES / 65536)) of="$TMPDIR/subset.trace" 2>/dev/null || true
ACTUAL_SIZE=$(stat -c%s "$TMPDIR/subset.trace")
ALIGNED=$(( (ACTUAL_SIZE / 64) * 64 ))
if [ "$ALIGNED" -ne "$ACTUAL_SIZE" ]; then
    truncate -s "$ALIGNED" "$TMPDIR/subset.trace"
    ACTUAL_SIZE=$ALIGNED
fi
NUM_INSTRS=$((ACTUAL_SIZE / 64))
echo "Subset: ${ACTUAL_SIZE} bytes (${NUM_INSTRS} instructions)"

benchmark_mode() {
    local MODE="$1"
    local EXTRA_FLAGS="$2"
    local CONFIG="$TMPDIR/${MODE}.config"
    local COMPRESSED="$TMPDIR/${MODE}.zl"
    local RESTORED="$TMPDIR/${MODE}.restored"

    echo ""
    echo "--- ${MODE} ---"

    # Train
    local TRAIN_START=$(date +%s%N)
    if [ -n "$EXTRA_FLAGS" ]; then
        "$TRACEZL" train "$TMPDIR/subset.trace" "$CONFIG" -t 4 $EXTRA_FLAGS 2>&1 | grep -E "(Selected|Training complete|history_bits)" || true
    else
        "$TRACEZL" train "$TMPDIR/subset.trace" "$CONFIG" -t 4 2>&1 | grep -E "(Selected|Training complete|history_bits)" || true
    fi
    local TRAIN_END=$(date +%s%N)
    local TRAIN_MS=$(( (TRAIN_END - TRAIN_START) / 1000000 ))

    # Compress
    local COMP_START=$(date +%s%N)
    "$TRACEZL" compress "$TMPDIR/subset.trace" "$COMPRESSED" "$CONFIG" -t 1 2>&1 | tail -1
    local COMP_END=$(date +%s%N)
    local COMP_MS=$(( (COMP_END - COMP_START) / 1000000 ))
    local COMP_SIZE=$(stat -c%s "$COMPRESSED")

    # Decompress
    local DECOMP_START=$(date +%s%N)
    "$TRACEZL" decompress "$COMPRESSED" "$RESTORED" "$CONFIG" -t 1 2>&1 | tail -1
    local DECOMP_END=$(date +%s%N)
    local DECOMP_MS=$(( (DECOMP_END - DECOMP_START) / 1000000 ))

    # Verify
    if cmp -s "$TMPDIR/subset.trace" "$RESTORED"; then
        local VERIFIED="PASS"
    else
        local VERIFIED="FAIL"
    fi

    local RATIO=$(echo "scale=2; $ACTUAL_SIZE / $COMP_SIZE" | bc)
    local COMP_SPEED="N/A"
    local DECOMP_SPEED="N/A"
    [ "$COMP_MS" -gt 0 ] && COMP_SPEED=$(echo "scale=1; $ACTUAL_SIZE / 1048576 * 1000 / $COMP_MS" | bc)
    [ "$DECOMP_MS" -gt 0 ] && DECOMP_SPEED=$(echo "scale=1; $ACTUAL_SIZE / 1048576 * 1000 / $DECOMP_MS" | bc)

    echo "${MODE}|${RATIO}|${COMP_SIZE}|${COMP_SPEED}|${DECOMP_SPEED}|${TRAIN_MS}|${VERIFIED}" >> "$TMPDIR/results.csv"
}

echo "mode|ratio|comp_size|comp_mb_s|decomp_mb_s|train_ms|verified" > "$TMPDIR/results.csv"

benchmark_mode "baseline" "--no-gshare"
benchmark_mode "gshare" ""

echo ""
echo "=========================================="
echo "  BENCHMARK RESULTS: BASELINE vs GSHARE"
echo "=========================================="
echo "Trace:       $TRACE_NAME"
echo "Subset size: ${ACTUAL_SIZE} bytes (${NUM_INSTRS} instructions)"
echo ""
printf "%-12s %10s %12s %12s %14s %10s %8s\n" "Mode" "Ratio" "Comp Size" "Comp MB/s" "Decomp MB/s" "Train ms" "Verify"
printf "%-12s %10s %12s %12s %14s %10s %8s\n" "----" "-----" "---------" "---------" "-----------" "--------" "------"
while IFS='|' read -r mode ratio comp_size comp_speed decomp_speed train_ms verified; do
    [ "$mode" = "mode" ] && continue
    printf "%-12s %10sx %12s %12s %14s %10s %8s\n" "$mode" "$ratio" "$comp_size" "$comp_speed" "$decomp_speed" "$train_ms" "$verified"
done < "$TMPDIR/results.csv"
echo "=========================================="
