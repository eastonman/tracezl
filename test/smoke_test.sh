#!/usr/bin/env bash
# Smoke test: train, compress, decompress, and verify round-trip integrity.
# Usage: ./test/smoke_test.sh <tracezl_binary> [trace_file]
set -euo pipefail

TRACEZL="${1:?Usage: $0 <tracezl_binary> [trace_file]}"
TRACE="${2:-test/sample.trace}"
TMPDIR=$(mktemp -d)
trap 'rm -rf "$TMPDIR"' EXIT

echo "Smoke test: $TRACE"
echo "  Using binary: $TRACEZL"
echo "  Temp dir: $TMPDIR"

echo "  Version:"
"$TRACEZL" --version

CONFIG="$TMPDIR/train.config"
COMPRESSED="$TMPDIR/compressed.zl"
RESTORED="$TMPDIR/restored.trace"

echo "  Training..."
"$TRACEZL" train "$TRACE" "$CONFIG" -t 2

echo "  Compressing..."
"$TRACEZL" compress "$TRACE" "$COMPRESSED" "$CONFIG" -s 10240 -t 2

echo "  Decompressing (zero-sidecar, no config)..."
"$TRACEZL" decompress "$COMPRESSED" "$RESTORED" -t 2

echo "  Verifying round-trip..."
if cmp -s "$TRACE" "$RESTORED"; then
    echo "  PASS: Round-trip verified (byte-for-byte match)"
else
    echo "  FAIL: Files differ!"
    exit 1
fi

echo "  Streaming pipe round-trip (stdin/stdout)..."
PIPE_OUT="$TMPDIR/pipe_restored.trace"
cat "$TRACE" | "$TRACEZL" compress - - "$CONFIG" -s 10240 -t 2 -q \
    | "$TRACEZL" decompress - -c -q > "$PIPE_OUT"

if cmp -s "$TRACE" "$PIPE_OUT"; then
    echo "  PASS: Streaming pipe round-trip verified"
else
    echo "  FAIL: Streaming pipe output differs!"
    exit 1
fi

echo "All smoke tests passed."
