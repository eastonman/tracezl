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

CONFIG="$TMPDIR/train.config"
COMPRESSED="$TMPDIR/compressed.zl"
RESTORED="$TMPDIR/restored.trace"

echo "  Training..."
"$TRACEZL" train "$TRACE" "$CONFIG" -t 2

echo "  Compressing..."
"$TRACEZL" compress "$TRACE" "$COMPRESSED" "$CONFIG" -s 10240 -t 2

echo "  Decompressing..."
"$TRACEZL" decompress "$COMPRESSED" "$RESTORED" "$CONFIG" -s 10240 -t 2

echo "  Verifying round-trip..."
if cmp -s "$TRACE" "$RESTORED"; then
    echo "  PASS: Round-trip verified (byte-for-byte match)"
    exit 0
else
    echo "  FAIL: Files differ!"
    exit 1
fi
