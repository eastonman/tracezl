#!/usr/bin/env bash
# benchmark.sh — Compare tracezl against xz, bzip2, zstd, gzip using matched-speed-tier methodology.
#
# Usage: ./benchmark.sh <trace_dir_or_file> [--subset-mb N] [--runs N] [--tracezl-bin PATH]
#                        [--tracezl-config PATH] [--train-mb N] [--tmpdir PATH]
set -uo pipefail

# ── Defaults ──────────────────────────────────────────────────────────────────
SUBSET_MB=100
TRAIN_MB=10
RUNS=3
TRACEZL_BIN=""
TRACEZL_CONFIG=""
TMPDIR_BASE="/dev/shm"
RECORD_SIZE=64

FAST_TIER=1000
BALANCED_TIER=200
NA_LOW_PCT=50   # codec marked N/A if max speed < this % of tier target (too slow)
NA_HIGH_MULT=3  # codec marked N/A if closest speed > this multiple of tier target (too fast)

# Calibration levels per codec
declare -A CALIBRATE_LEVELS
CALIBRATE_LEVELS[zstd]="--fast=9 --fast=5 --fast=3 --fast=1 -1 -3 -5 -7 -9 -12 -15 -19"
CALIBRATE_LEVELS[gzip]="-1 -3 -5 -6 -9"
CALIBRATE_LEVELS[xz]="-0 -1 -2 -3 -6"
CALIBRATE_LEVELS[bzip2]="-1 -3 -5 -9"

# ── Argument Parsing ─────────────────────────────────────────────────────────
TRACE_INPUT=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --subset-mb) SUBSET_MB="$2"; shift 2 ;;
        --train-mb) TRAIN_MB="$2"; shift 2 ;;
        --runs) RUNS="$2"; shift 2 ;;
        --tracezl-bin) TRACEZL_BIN="$2"; shift 2 ;;
        --tracezl-config) TRACEZL_CONFIG="$2"; shift 2 ;;
        --tmpdir) TMPDIR_BASE="$2"; shift 2 ;;
        -h|--help)
            echo "Usage: $0 <trace_dir_or_file> [--subset-mb N] [--runs N] [--train-mb N]"
            echo "       [--tracezl-bin PATH] [--tracezl-config PATH] [--tmpdir PATH]"
            exit 0 ;;
        *) TRACE_INPUT="$1"; shift ;;
    esac
done

if [[ -z "$TRACE_INPUT" ]]; then
    echo "Error: No trace directory or file specified." >&2
    exit 1
fi
if [[ ! -e "$TRACE_INPUT" ]]; then
    echo "Error: '$TRACE_INPUT' does not exist." >&2
    exit 1
fi

# ── Preflight Check ──────────────────────────────────────────────────────────
REQUIRED_TOOLS=(xz bzip2 zstd gzip bc)
MISSING_TOOLS=()
for tool in "${REQUIRED_TOOLS[@]}"; do
    if ! command -v "$tool" &>/dev/null; then
        MISSING_TOOLS+=("$tool")
    fi
done
if [[ ${#MISSING_TOOLS[@]} -gt 0 ]]; then
    echo "Error: Missing required tools: ${MISSING_TOOLS[*]}" >&2
    echo "Install them or use 'nix develop' to enter the dev shell." >&2
    exit 1
fi

if [[ -z "$TRACEZL_BIN" ]]; then
    if [[ -x "result/bin/tracezl" ]]; then
        TRACEZL_BIN="result/bin/tracezl"
    elif [[ -x "build/tracezl" ]]; then
        TRACEZL_BIN="build/tracezl"
    else
        echo "Error: tracezl binary not found. Build first or use --tracezl-bin." >&2
        exit 1
    fi
fi
echo "Using tracezl: $TRACEZL_BIN" >&2

# ── Find Trace Files ─────────────────────────────────────────────────────────
TRACE_FILES=()
if [[ -f "$TRACE_INPUT" ]]; then
    TRACE_FILES=("$TRACE_INPUT")
elif [[ -d "$TRACE_INPUT" ]]; then
    while IFS= read -r f; do
        TRACE_FILES+=("$f")
    done < <(find -L "$TRACE_INPUT" -type f \( \
        -name "*.trace" -o -name "*.champsimtrace" \
        -o -name "*.champsimtrace.xz" -o -name "*.trace.xz" \
        -o -name "*.champsimtrace.gz" -o -name "*.trace.gz" \
    \) 2>/dev/null | sort)
fi

if [[ ${#TRACE_FILES[@]} -eq 0 ]]; then
    echo "Error: No trace files found in '$TRACE_INPUT'." >&2
    exit 1
fi
echo "Found ${#TRACE_FILES[@]} trace file(s)." >&2

# ── Workspace ────────────────────────────────────────────────────────────────
WORK_DIR=$(mktemp -d "$TMPDIR_BASE/tracezl-bench.XXXXXX")
trap 'rm -rf "$WORK_DIR"' EXIT

# ── Helper Functions ─────────────────────────────────────────────────────────

materialize_subset() {
    local src="$1" dst="$2" subset_bytes="$3"
    local ext="${src##*.}"
    local pipe_statuses head_rc decompressor_rc

    # Run decompression pipeline and capture PIPESTATUS to distinguish
    # expected SIGPIPE (head closed early after reading enough bytes)
    # from real decompressor failures (corrupt input, missing file).
    case "$ext" in
        xz)
            xz -dc "$src" 2>/dev/null | head -c "$subset_bytes" > "$dst"
            pipe_statuses=("${PIPESTATUS[@]}")
            decompressor_rc="${pipe_statuses[0]}"
            head_rc="${pipe_statuses[1]}"
            ;;
        gz)
            gzip -dc "$src" 2>/dev/null | head -c "$subset_bytes" > "$dst"
            pipe_statuses=("${PIPESTATUS[@]}")
            decompressor_rc="${pipe_statuses[0]}"
            head_rc="${pipe_statuses[1]}"
            ;;
        trace|champsimtrace)
            head -c "$subset_bytes" "$src" > "$dst"
            decompressor_rc=0
            head_rc=$?
            ;;
        *)
            echo "Error: unsupported file extension '.$ext' for $src (expected .trace, .champsimtrace, .xz, or .gz)" >&2
            return 1
            ;;
    esac

    # head exit 0 means it read its full byte budget.
    # Decompressor exit 141 (SIGPIPE) is expected when head closes early.
    # Any other decompressor error with head also failing means real corruption.
    if [[ "$head_rc" -ne 0 ]]; then
        echo "Error: head failed (exit $head_rc) reading $src" >&2
        rm -f "$dst"
        return 1
    fi
    if [[ "$decompressor_rc" -ne 0 && "$decompressor_rc" -ne 141 ]]; then
        echo "Error: decompressor failed (exit $decompressor_rc) on $src" >&2
        rm -f "$dst"
        return 1
    fi

    if [[ ! -f "$dst" ]]; then
        echo "Error: failed to create subset from $src" >&2
        return 1
    fi

    local actual_size
    actual_size=$(stat -c%s "$dst" 2>/dev/null || stat -f%z "$dst")
    if [[ "$actual_size" -eq 0 ]]; then
        echo "Error: materialized subset from $src is empty" >&2
        return 1
    fi

    local aligned=$(( (actual_size / RECORD_SIZE) * RECORD_SIZE ))
    if [[ "$aligned" -lt "$actual_size" ]]; then
        truncate -s "$aligned" "$dst"
    fi
    if [[ "$aligned" -eq 0 ]]; then
        echo "Error: subset from $src has no complete records" >&2
        return 1
    fi

    echo "$aligned"
}

# Time a command, abort on failure, return wall-clock seconds.
time_cmd() {
    local start end rc
    start=$(date +%s%N)
    "$@" > /dev/null 2>&1
    rc=$?
    end=$(date +%s%N)
    if [[ $rc -ne 0 ]]; then
        echo "Error: command failed (exit $rc): $*" >&2
        return 1
    fi
    echo "scale=6; ($end - $start) / 1000000000" | bc
}

throughput() {
    echo "scale=2; $1 / 1048576 / $2" | bc
}

median() {
    local sorted
    sorted=($(printf '%s\n' "$@" | sort -g))
    local n=${#sorted[@]}
    if (( n % 2 == 1 )); then
        echo "${sorted[$((n / 2))]}"
    else
        local a="${sorted[$(( n/2 - 1 ))]}"
        local b="${sorted[$(( n/2 ))]}"
        echo "scale=6; ($a + $b) / 2" | bc
    fi
}

is_na() {
    local speed="$1" tier_target="$2"
    local low_threshold high_threshold
    low_threshold=$(echo "scale=2; $tier_target * $NA_LOW_PCT / 100" | bc)
    high_threshold=$(echo "scale=2; $tier_target * $NA_HIGH_MULT" | bc)
    # Too slow OR too fast for this tier
    (( $(echo "$speed < $low_threshold" | bc -l) )) || (( $(echo "$speed > $high_threshold" | bc -l) ))
}

# ── Per-Trace Calibration Function ────────────────────────────────────────────
# Calibrates codec levels for a specific trace's raw subset.
# Sets FAST_LEVEL/BALANCED_LEVEL/FAST_NA/BALANCED_NA arrays.
calibrate_codecs() {
    local calib_file="$1" calib_bytes="$2"
    echo "  Calibrating codecs on this trace's ${SUBSET_MB} MB subset..." >&2

    # Reset tier arrays for this trace
    FAST_LEVEL=() BALANCED_LEVEL=() FAST_SPEED=() BALANCED_SPEED=()
    FAST_NA=() BALANCED_NA=()

    for codec in zstd gzip xz bzip2; do
        echo "    Calibrating $codec..." >&2
        local best_fast_level="" best_fast_diff=999999 best_fast_speed=0
        local best_bal_level="" best_bal_diff=999999 best_bal_speed=0

        for level in ${CALIBRATE_LEVELS[$codec]}; do
            local calib_out="$WORK_DIR/calib_${codec}.out"
            local secs speed
            case "$codec" in
                zstd) secs=$(time_cmd zstd $level -o "$calib_out" "$calib_file") || continue ;;
                gzip) secs=$(time_cmd bash -c "gzip $level -c '$calib_file' > '$calib_out'") || continue ;;
                xz)   secs=$(time_cmd bash -c "xz $level -c '$calib_file' > '$calib_out'") || continue ;;
                bzip2) secs=$(time_cmd bash -c "bzip2 $level -c '$calib_file' > '$calib_out'") || continue ;;
            esac
            if (( $(echo "$secs < 0.001" | bc -l) )); then secs="0.001"; fi
            speed=$(throughput "$calib_bytes" "$secs")

            local diff_fast abs_diff_fast diff_bal abs_diff_bal
            diff_fast=$(echo "scale=2; $speed - $FAST_TIER" | bc)
            abs_diff_fast=$(echo "${diff_fast#-}")
            if (( $(echo "$abs_diff_fast < $best_fast_diff" | bc -l) )); then
                best_fast_diff="$abs_diff_fast"
                best_fast_level="$level"
                best_fast_speed="$speed"
            fi

            diff_bal=$(echo "scale=2; $speed - $BALANCED_TIER" | bc)
            abs_diff_bal=$(echo "${diff_bal#-}")
            if (( $(echo "$abs_diff_bal < $best_bal_diff" | bc -l) )); then
                best_bal_diff="$abs_diff_bal"
                best_bal_level="$level"
                best_bal_speed="$speed"
            fi
            rm -f "$calib_out"
        done

        if is_na "$best_fast_speed" "$FAST_TIER"; then
            FAST_NA[$codec]=1
            echo "      $codec: fast tier N/A (closest: ${best_fast_speed} MB/s)" >&2
        else
            FAST_LEVEL[$codec]="$best_fast_level"
            FAST_SPEED[$codec]="$best_fast_speed"
            echo "      $codec: fast tier -> $best_fast_level (${best_fast_speed} MB/s)" >&2
        fi

        if is_na "$best_bal_speed" "$BALANCED_TIER"; then
            BALANCED_NA[$codec]=1
            echo "      $codec: balanced tier N/A (closest: ${best_bal_speed} MB/s)" >&2
        else
            BALANCED_LEVEL[$codec]="$best_bal_level"
            BALANCED_SPEED[$codec]="$best_bal_speed"
            echo "      $codec: balanced tier -> $best_bal_level (${best_bal_speed} MB/s)" >&2
        fi
    done
}

declare -A FAST_LEVEL BALANCED_LEVEL FAST_SPEED BALANCED_SPEED
declare -A FAST_NA BALANCED_NA

# ── Benchmark Execution ──────────────────────────────────────────────────────
SUBSET_BYTES=$(( SUBSET_MB * 1024 * 1024 ))
SUBSET_BYTES=$(( (SUBSET_BYTES / RECORD_SIZE) * RECORD_SIZE ))
TRAIN_BYTES=$(( TRAIN_MB * 1024 * 1024 ))
TRAIN_BYTES=$(( (TRAIN_BYTES / RECORD_SIZE) * RECORD_SIZE ))

ALL_RESULTS=()

run_codec_benchmark() {
    local label="$1" compress_cmd="$2" decompress_cmd="$3"
    local codec_out="$4" codec_decomp="$5" raw_file="$6" actual_bytes="$7"
    local comp_times=() decomp_times=()

    # Warmup compress
    echo "      warmup compress..." >&2
    eval "$compress_cmd" > /dev/null 2>&1 || { echo "      Error: $label compress failed" >&2; return 1; }
    local comp_size
    comp_size=$(stat -c%s "$codec_out" 2>/dev/null || stat -f%z "$codec_out")

    # Timed compress runs
    for (( r=1; r<=RUNS; r++ )); do
        rm -f "$codec_out"
        local t
        t=$(eval "time_cmd $compress_cmd") || { echo "      Error: $label compress run $r failed" >&2; return 1; }
        comp_times+=("$t")
        local spd
        spd=$(throughput "$actual_bytes" "$t")
        echo "      compress run $r: ${t}s (${spd} MB/s)" >&2
    done

    # Warmup decompress + round-trip verification
    echo "      warmup decompress..." >&2
    eval "$decompress_cmd" > /dev/null 2>&1 || { echo "      Error: $label decompress failed" >&2; return 1; }
    if ! cmp -s "$raw_file" "$codec_decomp"; then
        echo "      Error: $label round-trip mismatch (decompressed != original)" >&2
        return 1
    fi
    echo "      round-trip verified" >&2

    # Timed decompress runs
    for (( r=1; r<=RUNS; r++ )); do
        rm -f "$codec_decomp"
        local t
        t=$(eval "time_cmd $decompress_cmd") || { echo "      Error: $label decompress run $r failed" >&2; return 1; }
        decomp_times+=("$t")
        local spd
        spd=$(throughput "$actual_bytes" "$t")
        echo "      decompress run $r: ${t}s (${spd} MB/s)" >&2
    done

    local med_comp med_decomp ratio comp_speed decomp_speed
    med_comp=$(median "${comp_times[@]}")
    med_decomp=$(median "${decomp_times[@]}")
    ratio=$(echo "scale=2; $actual_bytes / $comp_size" | bc)
    comp_speed=$(throughput "$actual_bytes" "$med_comp")
    decomp_speed=$(throughput "$actual_bytes" "$med_decomp")

    echo "      median: compress ${comp_speed} MB/s, decompress ${decomp_speed} MB/s, ratio ${ratio}x" >&2
    echo "$ratio|$comp_speed|$decomp_speed"
}

TRACE_INDEX=0
for trace_file in "${TRACE_FILES[@]}"; do
    # Use index prefix + basename for unique trace names (handles duplicate basenames)
    trace_basename=$(basename "$trace_file" | sed 's/\.champsimtrace\.xz//' | sed 's/\.champsimtrace\.gz//' | sed 's/\.champsimtrace//' | sed 's/\.trace\.\(xz\|gz\)//' | sed 's/\.trace//')
    trace_name="${TRACE_INDEX}_${trace_basename}"
    TRACE_INDEX=$((TRACE_INDEX + 1))
    echo "" >&2
    echo "=== Benchmarking: $trace_name ===" >&2

    RAW_FILE="$WORK_DIR/raw_${trace_name}.trace"
    if ! actual_bytes=$(materialize_subset "$trace_file" "$RAW_FILE" "$SUBSET_BYTES"); then
        echo "Error: failed to materialize subset from $trace_file" >&2
        exit 1
    fi

    if [[ "$actual_bytes" -lt "$RECORD_SIZE" ]]; then
        echo "  Warning: trace too small ($actual_bytes bytes), skipping." >&2
        continue
    fi
    echo "  Subset: $((actual_bytes / 1024 / 1024)) MB ($actual_bytes bytes)" >&2

    # Train tracezl on a smaller slice for speed
    local_config="$TRACEZL_CONFIG"
    training_time="N/A"
    if [[ -z "$local_config" ]]; then
        local_config="$WORK_DIR/tracezl_${trace_name}.config"
        TRAIN_FILE="$WORK_DIR/train_${trace_name}.trace"
        if ! materialize_subset "$trace_file" "$TRAIN_FILE" "$TRAIN_BYTES" > /dev/null; then
            echo "Error: failed to materialize training subset from $trace_file" >&2
            exit 1
        fi
        echo "  Training tracezl on ${TRAIN_MB} MB slice..." >&2
        train_start=$(date +%s%N)
        if ! "$TRACEZL_BIN" train "$TRAIN_FILE" "$local_config" -t 2 > /dev/null 2>&1; then
            echo "Error: tracezl training failed for $trace_name" >&2
            exit 1
        fi
        train_end=$(date +%s%N)
        training_time=$(echo "scale=2; ($train_end - $train_start) / 1000000000" | bc)
        echo "  Training time: ${training_time}s" >&2
        rm -f "$TRAIN_FILE"
    fi

    # Calibrate codec levels on THIS trace's raw subset
    calibrate_codecs "$RAW_FILE" "$actual_bytes"

    # Use smaller chunk size so tracezl multi-threading is effective
    TZL_CHUNK_SIZE=$(( 10 * 1024 * 1024 ))  # 10 MB chunks for 2 threads on 100 MB

    # tracezl has no compression-level knob; measure its natural speed once
    echo "    tracezl (chunk ${TZL_CHUNK_SIZE} bytes)..." >&2
    tzl_compressed="$WORK_DIR/bench_tzl.zl"
    tzl_restored="$WORK_DIR/bench_tzl.restored"

    if ! tzl_result=$(run_codec_benchmark "tracezl" \
        "'$TRACEZL_BIN' compress '$RAW_FILE' '$tzl_compressed' '$local_config' -s $TZL_CHUNK_SIZE -t 2" \
        "'$TRACEZL_BIN' decompress '$tzl_compressed' '$tzl_restored' '$local_config' -s $TZL_CHUNK_SIZE -t 2" \
        "$tzl_compressed" "$tzl_restored" "$RAW_FILE" "$actual_bytes"); then
        echo "Error: tracezl benchmark failed for $trace_name" >&2
        exit 1
    fi

    IFS='|' read -r tzl_ratio tzl_comp_speed tzl_decomp_speed <<< "$tzl_result"
    rm -f "$tzl_compressed" "$tzl_restored"

    # Determine which tiers tracezl qualifies for based on its measured speed
    for tier_name in "fast" "balanced"; do
        if [[ "$tier_name" == "fast" ]]; then tier_target=$FAST_TIER; else tier_target=$BALANCED_TIER; fi

        if is_na "$tzl_comp_speed" "$tier_target"; then
            ALL_RESULTS+=("$trace_name|$tier_name|tracezl|N/A|N/A|N/A|N/A|$training_time")
        else
            ALL_RESULTS+=("$trace_name|$tier_name|tracezl|trained|$tzl_ratio|$tzl_comp_speed|$tzl_decomp_speed|$training_time")
        fi
    done

    # Benchmark standard codecs per tier
    for tier_name in "fast" "balanced"; do
        if [[ "$tier_name" == "fast" ]]; then tier_target=$FAST_TIER; else tier_target=$BALANCED_TIER; fi
        echo "  --- $tier_name tier (~${tier_target} MB/s) ---" >&2

        for codec in zstd gzip xz bzip2; do
            local_level=""
            if [[ "$tier_name" == "fast" ]]; then
                if [[ -n "${FAST_NA[$codec]+x}" ]]; then
                    ALL_RESULTS+=("$trace_name|$tier_name|$codec|N/A|N/A|N/A|N/A|")
                    echo "    $codec: N/A for $tier_name tier" >&2
                    continue
                fi
                local_level="${FAST_LEVEL[$codec]}"
            else
                if [[ -n "${BALANCED_NA[$codec]+x}" ]]; then
                    ALL_RESULTS+=("$trace_name|$tier_name|$codec|N/A|N/A|N/A|N/A|")
                    echo "    $codec: N/A for $tier_name tier" >&2
                    continue
                fi
                local_level="${BALANCED_LEVEL[$codec]}"
            fi

            echo "    $codec (level $local_level)..." >&2
            codec_out="$WORK_DIR/bench_${codec}.out"
            codec_decomp="$WORK_DIR/bench_${codec}.decomp"

            result=""
            case "$codec" in
                zstd) result=$(run_codec_benchmark "$codec" \
                    "zstd $local_level -o '$codec_out' '$RAW_FILE'" \
                    "zstd -d -o '$codec_decomp' '$codec_out'" \
                    "$codec_out" "$codec_decomp" "$RAW_FILE" "$actual_bytes") ;;
                gzip) result=$(run_codec_benchmark "$codec" \
                    "bash -c \"gzip $local_level -c '$RAW_FILE' > '$codec_out'\"" \
                    "bash -c \"gzip -dc '$codec_out' > '$codec_decomp'\"" \
                    "$codec_out" "$codec_decomp" "$RAW_FILE" "$actual_bytes") ;;
                xz) result=$(run_codec_benchmark "$codec" \
                    "bash -c \"xz $local_level -c '$RAW_FILE' > '$codec_out'\"" \
                    "bash -c \"xz -dc '$codec_out' > '$codec_decomp'\"" \
                    "$codec_out" "$codec_decomp" "$RAW_FILE" "$actual_bytes") ;;
                bzip2) result=$(run_codec_benchmark "$codec" \
                    "bash -c \"bzip2 $local_level -c '$RAW_FILE' > '$codec_out'\"" \
                    "bash -c \"bzip2 -dc '$codec_out' > '$codec_decomp'\"" \
                    "$codec_out" "$codec_decomp" "$RAW_FILE" "$actual_bytes") ;;
            esac

            if [[ -z "$result" ]]; then
                echo "Error: $codec benchmark failed for $trace_name ($tier_name tier)" >&2
                exit 1
            fi

            IFS='|' read -r c_ratio c_comp c_decomp <<< "$result"
            ALL_RESULTS+=("$trace_name|$tier_name|$codec|$local_level|$c_ratio|$c_comp|$c_decomp|")
            rm -f "$codec_out" "$codec_decomp"
        done
    done

    rm -f "$RAW_FILE"
done

# ── Output ───────────────────────────────────────────────────────────────────
echo ""
echo "## Benchmark Results"
echo ""
echo "- Subset size: ${SUBSET_MB} MB (record-aligned at ${RECORD_SIZE} bytes)"
echo "- Training subset: ${TRAIN_MB} MB"
echo "- Runs per codec per tier: ${RUNS} (median reported)"
echo "- Noise elimination: all I/O on tmpfs ($TMPDIR_BASE), warmup run before measurement"
echo "- Throughput = original_bytes / wall_clock_seconds"
echo "- N/A threshold: codec marked N/A if speed < ${NA_LOW_PCT}% of tier target (too slow) or > ${NA_HIGH_MULT}x tier target (too fast)"
echo ""

for tier_name in "fast" "balanced"; do
    if [[ "$tier_name" == "fast" ]]; then
        echo "### Fast Tier (~${FAST_TIER} MB/s target)"
    else
        echo "### Balanced Tier (~${BALANCED_TIER} MB/s target)"
    fi
    echo ""
    echo "| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time (s) |"
    echo "|-------|-------|-------|------:|----------------:|------------------:|------------------:|"

    for entry in "${ALL_RESULTS[@]}"; do
        IFS='|' read -r trace tier codec level ratio comp_speed decomp_speed train_time <<< "$entry"
        if [[ "$tier" != "$tier_name" ]]; then continue; fi
        printf "| %s | %s | %s | %s | %s | %s | %s |\n" \
            "$trace" "$codec" "$level" "$ratio" "$comp_speed" "$decomp_speed" "${train_time:-}"
    done
    echo ""
done
