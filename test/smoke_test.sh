#!/usr/bin/env bash
# Smoke test: built-in presets, info, verify, skip-instructions, streaming pipes, and custom training.
# Usage: ./test/smoke_test.sh <tracezl_binary> [trace_file]
set -euo pipefail

TRACEZL="${1:?Usage: $0 <tracezl_binary> [trace_file]}"
TRACE="${2:-test/sample.trace}"
TMPDIR=$(mktemp -d)
trap 'rm -rf "$TMPDIR"' EXIT

echo "Smoke test: $TRACE"
echo "  Using binary: $TRACEZL"

echo "  Version:"
"$TRACEZL" --version

for PRESET in fast default max; do
    echo "  Testing built-in preset: $PRESET..."
    OUT_TZL="$TMPDIR/sample_${PRESET}.tzl"
    OUT_RAW="$TMPDIR/sample_${PRESET}.raw"
    "$TRACEZL" compress "$TRACE" -o "$OUT_TZL" --preset "$PRESET" -s 16K -t 2 -q
    "$TRACEZL" info "$OUT_TZL" > "$TMPDIR/info_${PRESET}.txt"
    "$TRACEZL" verify "$OUT_TZL" -t 2 -q
    "$TRACEZL" decompress "$OUT_TZL" -o "$OUT_RAW" -t 2 -q
    cmp -s "$TRACE" "$OUT_RAW"
    echo "    PASS: $PRESET round-trip + info + verify"
done

echo "  Testing --skip-instructions via SEEK_INDEX..."
SKIP_OUT="$TMPDIR/skip_300.raw"
"$TRACEZL" decompress "$TMPDIR/sample_default.tzl" -o "$SKIP_OUT" --skip-instructions 300 -t 1 -q
tail -c +$((300 * 64 + 1)) "$TRACE" > "$TMPDIR/expected_skip_300.raw"
cmp -s "$TMPDIR/expected_skip_300.raw" "$SKIP_OUT"
echo "    PASS: --skip-instructions 300 verified"

echo "  Testing streaming pipe round-trip (stdin -> stdout)..."
PIPE_OUT="$TMPDIR/pipe_restored.trace"
cat "$TRACE" | "$TRACEZL" compress - -c --preset default -s 16K -t 2 -q \
    | "$TRACEZL" decompress - -c -q > "$PIPE_OUT"
cmp -s "$TRACE" "$PIPE_OUT"
echo "    PASS: streaming pipe round-trip verified"

if "$TRACEZL" --version | grep -q "training: enabled"; then
    echo "  Testing custom fused ACE training..."
    MODEL="$TMPDIR/custom.model"
    CUSTOM_TZL="$TMPDIR/custom.tzl"
    CUSTOM_RAW="$TMPDIR/custom.raw"
    "$TRACEZL" train "$TRACE" -o "$MODEL" --time 5 --min-decomp-mibs 100 -t 2
    "$TRACEZL" compress "$TRACE" -o "$CUSTOM_TZL" --config "$MODEL" -s 16K -t 2 -q
    "$TRACEZL" decompress "$CUSTOM_TZL" -o "$CUSTOM_RAW" -t 1 -q
    cmp -s "$TRACE" "$CUSTOM_RAW"
    echo "    PASS: custom trained model round-trip verified"
fi

echo "All smoke tests passed."
