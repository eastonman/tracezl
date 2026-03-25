#!/usr/bin/env bash
# benchmark.sh — Compare tracezl against xz, bzip2, zstd, gzip using matched-speed-tier methodology.
#
# Usage: ./benchmark.sh <trace_dir_or_file> [--subset-mb N] [--runs N] [--tracezl-bin PATH] [--tracezl-config PATH]
#
# The script:
#   1. Validates inputs and preflights required tools
#   2. Finds .trace / .xz / .gz trace files (recursing into subdirectories)
#   3. Materializes raw subsets (record-aligned) in tmpfs
#   4. Runs calibration to find compression levels matching each speed tier
#   5. Runs timed benchmarks with warmup + N iterations, reports median
#   6. Outputs markdown-formatted results table
set -uo pipefail
# Note: -e omitted because pipe operations (xz -dc | head -c) produce expected SIGPIPE

# ── Defaults ──────────────────────────────────────────────────────────────────
SUBSET_MB=300
RUNS=3
TRACEZL_BIN=""
TRACEZL_CONFIG=""
TMPDIR_BASE="/dev/shm"
RECORD_SIZE=64

# Speed tier targets (MB/s)
FAST_TIER=1000
BALANCED_TIER=200

# Codec levels to calibrate across
declare -A CALIBRATE_LEVELS
CALIBRATE_LEVELS[zstd]="--fast=9 --fast=5 --fast=3 --fast=1 -1 -3 -5 -7"
CALIBRATE_LEVELS[gzip]="-1 -3 -5 -6 -9"
CALIBRATE_LEVELS[xz]="-0 -1 -2 -3 -6"
CALIBRATE_LEVELS[bzip2]="-1 -3 -5 -9"

# ── Argument Parsing ─────────────────────────────────────────────────────────
TRACE_INPUT=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --subset-mb) SUBSET_MB="$2"; shift 2 ;;
        --runs) RUNS="$2"; shift 2 ;;
        --tracezl-bin) TRACEZL_BIN="$2"; shift 2 ;;
        --tracezl-config) TRACEZL_CONFIG="$2"; shift 2 ;;
        --tmpdir) TMPDIR_BASE="$2"; shift 2 ;;
        -h|--help)
            echo "Usage: $0 <trace_dir_or_file> [--subset-mb N] [--runs N] [--tracezl-bin PATH] [--tracezl-config PATH]"
            exit 0 ;;
        *) TRACE_INPUT="$1"; shift ;;
    esac
done

if [[ -z "$TRACE_INPUT" ]]; then
    echo "Error: No trace directory or file specified." >&2
    echo "Usage: $0 <trace_dir_or_file> [options]" >&2
    exit 1
fi

if [[ ! -e "$TRACE_INPUT" ]]; then
    echo "Error: '$TRACE_INPUT' does not exist." >&2
    exit 1
fi

# ── Preflight Check ──────────────────────────────────────────────────────────
MISSING_TOOLS=()
for tool in xz bzip2 zstd gzip; do
    if ! command -v "$tool" &>/dev/null; then
        MISSING_TOOLS+=("$tool")
    fi
done
if ! command -v /usr/bin/time &>/dev/null && ! command -v time &>/dev/null; then
    # Fall back to bash time
    :
fi

if [[ ${#MISSING_TOOLS[@]} -gt 0 ]]; then
    echo "Error: Missing required tools: ${MISSING_TOOLS[*]}" >&2
    echo "Install them or use 'nix develop' to enter the dev shell." >&2
    exit 1
fi

# Find tracezl binary
if [[ -z "$TRACEZL_BIN" ]]; then
    if [[ -x "build/tracezl" ]]; then
        TRACEZL_BIN="build/tracezl"
    elif [[ -x "result/bin/tracezl" ]]; then
        TRACEZL_BIN="result/bin/tracezl"
    else
        echo "Error: tracezl binary not found. Build first or use --tracezl-bin." >&2
        exit 1
    fi
fi

# ── Find Trace Files ─────────────────────────────────────────────────────────
TRACE_FILES=()
if [[ -f "$TRACE_INPUT" ]]; then
    TRACE_FILES=("$TRACE_INPUT")
elif [[ -d "$TRACE_INPUT" ]]; then
    while IFS= read -r f; do
        TRACE_FILES+=("$f")
        if [[ ${#TRACE_FILES[@]} -ge 20 ]]; then break; fi
    done < <(find -L "$TRACE_INPUT" -type f \( -name "*.trace" -o -name "*.champsimtrace.xz" -o -name "*.trace.xz" -o -name "*.trace.gz" \) 2>/dev/null)
fi

if [[ ${#TRACE_FILES[@]} -eq 0 ]]; then
    echo "Error: No trace files found in '$TRACE_INPUT'." >&2
    exit 1
fi

echo "Found ${#TRACE_FILES[@]} trace file(s)." >&2

# ── Helper Functions ─────────────────────────────────────────────────────────

# Create a tmpfs workspace
WORK_DIR=$(mktemp -d "$TMPDIR_BASE/tracezl-bench.XXXXXX")
trap 'rm -rf "$WORK_DIR"' EXIT

# Materialize a raw, record-aligned subset from a trace file into tmpfs
# Usage: materialize_subset <source_file> <output_path> <subset_bytes>
materialize_subset() {
    local src="$1" dst="$2" subset_bytes="$3"
    local ext="${src##*.}"

    if [[ "$ext" == "xz" ]]; then
        xz -dc "$src" 2>/dev/null | head -c "$subset_bytes" > "$dst" || true
    elif [[ "$ext" == "gz" ]]; then
        gzip -dc "$src" 2>/dev/null | head -c "$subset_bytes" > "$dst" || true
    else
        head -c "$subset_bytes" "$src" > "$dst" || true
    fi

    # Ensure record alignment
    local actual_size
    actual_size=$(stat -c%s "$dst" 2>/dev/null || stat -f%z "$dst")
    local aligned=$(( (actual_size / RECORD_SIZE) * RECORD_SIZE ))
    if [[ "$aligned" -lt "$actual_size" ]]; then
        truncate -s "$aligned" "$dst"
    fi

    echo "$aligned"
}

# Time a command, return wall-clock seconds (as float)
# Usage: time_cmd <cmd...>
time_cmd() {
    local start end
    start=$(date +%s%N)
    "$@" > /dev/null 2>&1
    end=$(date +%s%N)
    echo "scale=6; ($end - $start) / 1000000000" | bc
}

# Compute throughput: original_bytes / seconds -> MB/s
# Usage: throughput <bytes> <seconds>
throughput() {
    echo "scale=2; $1 / 1048576 / $2" | bc
}

# Get median of sorted values (odd-count only for simplicity, or middle of even)
# Usage: median <val1> <val2> ...
median() {
    local sorted
    sorted=($(printf '%s\n' "$@" | sort -g))
    local n=${#sorted[@]}
    local mid=$(( n / 2 ))
    echo "${sorted[$mid]}"
}

# ── Calibration: find best level per tier for each codec ─────────────────────

# Use a small calibration slice (first ~10MB of first available raw trace)
CALIB_SIZE=$(( 10 * 1024 * 1024 ))
CALIB_SIZE=$(( (CALIB_SIZE / RECORD_SIZE) * RECORD_SIZE ))
CALIB_FILE="$WORK_DIR/calib.trace"

# Materialize calibration data from first trace
echo "Preparing calibration data..." >&2
materialize_subset "${TRACE_FILES[0]}" "$CALIB_FILE" "$CALIB_SIZE" > /dev/null

CALIB_ACTUAL=$(stat -c%s "$CALIB_FILE" 2>/dev/null || stat -f%z "$CALIB_FILE")
echo "Calibration data: $((CALIB_ACTUAL / 1024 / 1024)) MB" >&2

declare -A FAST_LEVEL BALANCED_LEVEL FAST_SPEED BALANCED_SPEED
declare -A FAST_NA BALANCED_NA

for codec in zstd gzip xz bzip2; do
    echo "  Calibrating $codec..." >&2
    best_fast_level="" best_fast_diff=999999 best_fast_speed=0
    best_bal_level="" best_bal_diff=999999 best_bal_speed=0

    for level in ${CALIBRATE_LEVELS[$codec]}; do
        local_out="$WORK_DIR/calib_${codec}.out"

        # Compress with this level
        case "$codec" in
            zstd) secs=$(time_cmd zstd $level -o "$local_out" "$CALIB_FILE") ;;
            gzip) secs=$(time_cmd bash -c "gzip $level -c '$CALIB_FILE' > '$local_out'") ;;
            xz)   secs=$(time_cmd bash -c "xz $level -c '$CALIB_FILE' > '$local_out'") ;;
            bzip2) secs=$(time_cmd bash -c "bzip2 $level -c '$CALIB_FILE' > '$local_out'") ;;
        esac

        if (( $(echo "$secs < 0.001" | bc -l) )); then secs="0.001"; fi
        speed=$(throughput "$CALIB_ACTUAL" "$secs")

        # Check fast tier
        diff_fast=$(echo "scale=2; $speed - $FAST_TIER" | bc)
        abs_diff_fast=$(echo "${diff_fast#-}")
        if (( $(echo "$abs_diff_fast < $best_fast_diff" | bc -l) )); then
            best_fast_diff="$abs_diff_fast"
            best_fast_level="$level"
            best_fast_speed="$speed"
        fi

        # Check balanced tier
        diff_bal=$(echo "scale=2; $speed - $BALANCED_TIER" | bc)
        abs_diff_bal=$(echo "${diff_bal#-}")
        if (( $(echo "$abs_diff_bal < $best_bal_diff" | bc -l) )); then
            best_bal_diff="$abs_diff_bal"
            best_bal_level="$level"
            best_bal_speed="$speed"
        fi

        rm -f "$local_out"
    done

    # Fast tier: if best speed is < 50% of target, mark N/A
    if (( $(echo "$best_fast_speed < $FAST_TIER * 0.3" | bc -l) )); then
        FAST_NA[$codec]=1
        echo "    $codec: fast tier N/A (max calibrated speed: ${best_fast_speed} MB/s)" >&2
    else
        FAST_LEVEL[$codec]="$best_fast_level"
        FAST_SPEED[$codec]="$best_fast_speed"
        echo "    $codec: fast tier -> level $best_fast_level (${best_fast_speed} MB/s)" >&2
    fi

    BALANCED_LEVEL[$codec]="$best_bal_level"
    BALANCED_SPEED[$codec]="$best_bal_speed"
    echo "    $codec: balanced tier -> level $best_bal_level (${best_bal_speed} MB/s)" >&2
done

# ── Benchmark Execution ──────────────────────────────────────────────────────

SUBSET_BYTES=$(( SUBSET_MB * 1024 * 1024 ))
SUBSET_BYTES=$(( (SUBSET_BYTES / RECORD_SIZE) * RECORD_SIZE ))

# Results accumulator
ALL_RESULTS=()

for trace_file in "${TRACE_FILES[@]}"; do
    trace_name=$(basename "$trace_file" | sed 's/\.champsimtrace\.xz//' | sed 's/\.trace\.\(xz\|gz\)//' | sed 's/\.trace//')
    echo "" >&2
    echo "=== Benchmarking: $trace_name ===" >&2

    RAW_FILE="$WORK_DIR/raw_${trace_name}.trace"
    actual_bytes=$(materialize_subset "$trace_file" "$RAW_FILE" "$SUBSET_BYTES")

    if [[ "$actual_bytes" -lt "$RECORD_SIZE" ]]; then
        echo "  Warning: trace too small ($actual_bytes bytes), skipping." >&2
        continue
    fi

    echo "  Subset: $((actual_bytes / 1024 / 1024)) MB ($actual_bytes bytes)" >&2

    # Train tracezl if no config provided
    local_config="$TRACEZL_CONFIG"
    training_time="N/A"
    if [[ -z "$local_config" ]]; then
        local_config="$WORK_DIR/tracezl_${trace_name}.config"
        echo "  Training tracezl..." >&2
        train_start=$(date +%s%N)
        "$TRACEZL_BIN" train "$RAW_FILE" "$local_config" -t 2 > /dev/null 2>&1
        train_end=$(date +%s%N)
        training_time=$(echo "scale=2; ($train_end - $train_start) / 1000000000" | bc)
        echo "  Training time: ${training_time}s" >&2
    fi

    # Benchmark each tier
    for tier_name in "fast" "balanced"; do
        if [[ "$tier_name" == "fast" ]]; then
            tier_target=$FAST_TIER
        else
            tier_target=$BALANCED_TIER
        fi

        echo "  --- $tier_name tier (~${tier_target} MB/s) ---" >&2

        # Benchmark tracezl (no level concept — uses trained model)
        echo "    tracezl..." >&2
        comp_times=() decomp_times=()
        tzl_compressed="$WORK_DIR/bench_tzl.zl"
        tzl_restored="$WORK_DIR/bench_tzl.restored"

        # Warmup
        "$TRACEZL_BIN" compress "$RAW_FILE" "$tzl_compressed" "$local_config" -t 2 > /dev/null 2>&1
        comp_size=$(stat -c%s "$tzl_compressed" 2>/dev/null || stat -f%z "$tzl_compressed")

        for (( r=0; r<RUNS; r++ )); do
            rm -f "$tzl_compressed"
            t=$(time_cmd "$TRACEZL_BIN" compress "$RAW_FILE" "$tzl_compressed" "$local_config" -t 2)
            comp_times+=("$t")
        done

        # Warmup decompress
        "$TRACEZL_BIN" decompress "$tzl_compressed" "$tzl_restored" "$local_config" -t 2 > /dev/null 2>&1

        for (( r=0; r<RUNS; r++ )); do
            rm -f "$tzl_restored"
            t=$(time_cmd "$TRACEZL_BIN" decompress "$tzl_compressed" "$tzl_restored" "$local_config" -t 2)
            decomp_times+=("$t")
        done

        med_comp=$(median "${comp_times[@]}")
        med_decomp=$(median "${decomp_times[@]}")
        tzl_ratio=$(echo "scale=2; $actual_bytes / $comp_size" | bc)
        tzl_comp_speed=$(throughput "$actual_bytes" "$med_comp")
        tzl_decomp_speed=$(throughput "$actual_bytes" "$med_decomp")

        ALL_RESULTS+=("$trace_name|$tier_name|tracezl|trained|$tzl_ratio|$tzl_comp_speed|$tzl_decomp_speed|$training_time")

        rm -f "$tzl_compressed" "$tzl_restored"

        # Benchmark standard codecs
        for codec in zstd gzip xz bzip2; do
            level_var=""
            if [[ "$tier_name" == "fast" ]]; then
                if [[ -n "${FAST_NA[$codec]+x}" ]]; then
                    ALL_RESULTS+=("$trace_name|$tier_name|$codec|N/A|N/A|N/A|N/A|")
                    echo "    $codec: N/A for fast tier" >&2
                    continue
                fi
                level_var="${FAST_LEVEL[$codec]}"
            else
                level_var="${BALANCED_LEVEL[$codec]}"
            fi

            echo "    $codec (level $level_var)..." >&2

            codec_out="$WORK_DIR/bench_${codec}.out"
            codec_decomp="$WORK_DIR/bench_${codec}.decomp"
            comp_times=() decomp_times=()

            # Warmup compress
            case "$codec" in
                zstd) zstd $level_var -o "$codec_out" "$RAW_FILE" > /dev/null 2>&1 ;;
                gzip) gzip $level_var -c "$RAW_FILE" > "$codec_out" 2>/dev/null ;;
                xz)   xz $level_var -c "$RAW_FILE" > "$codec_out" 2>/dev/null ;;
                bzip2) bzip2 $level_var -c "$RAW_FILE" > "$codec_out" 2>/dev/null ;;
            esac
            codec_comp_size=$(stat -c%s "$codec_out" 2>/dev/null || stat -f%z "$codec_out")

            for (( r=0; r<RUNS; r++ )); do
                rm -f "$codec_out"
                case "$codec" in
                    zstd) t=$(time_cmd zstd $level_var -o "$codec_out" "$RAW_FILE") ;;
                    gzip) t=$(time_cmd bash -c "gzip $level_var -c '$RAW_FILE' > '$codec_out'") ;;
                    xz)   t=$(time_cmd bash -c "xz $level_var -c '$RAW_FILE' > '$codec_out'") ;;
                    bzip2) t=$(time_cmd bash -c "bzip2 $level_var -c '$RAW_FILE' > '$codec_out'") ;;
                esac
                comp_times+=("$t")
            done

            # Warmup decompress
            case "$codec" in
                zstd) zstd -d -o "$codec_decomp" "$codec_out" > /dev/null 2>&1 ;;
                gzip) gzip -dc "$codec_out" > "$codec_decomp" 2>/dev/null ;;
                xz)   xz -dc "$codec_out" > "$codec_decomp" 2>/dev/null ;;
                bzip2) bzip2 -dc "$codec_out" > "$codec_decomp" 2>/dev/null ;;
            esac

            for (( r=0; r<RUNS; r++ )); do
                rm -f "$codec_decomp"
                case "$codec" in
                    zstd) t=$(time_cmd zstd -d -o "$codec_decomp" "$codec_out") ;;
                    gzip) t=$(time_cmd bash -c "gzip -dc '$codec_out' > '$codec_decomp'") ;;
                    xz)   t=$(time_cmd bash -c "xz -dc '$codec_out' > '$codec_decomp'") ;;
                    bzip2) t=$(time_cmd bash -c "bzip2 -dc '$codec_out' > '$codec_decomp'") ;;
                esac
                decomp_times+=("$t")
            done

            med_comp=$(median "${comp_times[@]}")
            med_decomp=$(median "${decomp_times[@]}")
            ratio=$(echo "scale=2; $actual_bytes / $codec_comp_size" | bc)
            comp_speed=$(throughput "$actual_bytes" "$med_comp")
            decomp_speed=$(throughput "$actual_bytes" "$med_decomp")

            ALL_RESULTS+=("$trace_name|$tier_name|$codec|$level_var|$ratio|$comp_speed|$decomp_speed|")

            rm -f "$codec_out" "$codec_decomp"
        done
    done

    rm -f "$RAW_FILE"
done

# ── Output Results ───────────────────────────────────────────────────────────

echo ""
echo "## Benchmark Results"
echo ""
echo "Methodology: matched-speed-tier comparison with ${RUNS} runs per codec, median reported."
echo "Noise elimination: all I/O on tmpfs ($TMPDIR_BASE), warmup run before measurement."
echo "Throughput = original_bytes / wall_clock_seconds."
echo ""

# Group by tier
for tier_name in "fast" "balanced"; do
    if [[ "$tier_name" == "fast" ]]; then
        echo "### Fast Tier (~${FAST_TIER} MB/s target)"
    else
        echo "### Balanced Tier (~${BALANCED_TIER} MB/s target)"
    fi
    echo ""
    echo "| Trace | Codec | Level | Ratio | Compress (MB/s) | Decompress (MB/s) | Training Time |"
    echo "|-------|-------|-------|------:|----------------:|------------------:|--------------:|"

    for entry in "${ALL_RESULTS[@]}"; do
        IFS='|' read -r trace tier codec level ratio comp_speed decomp_speed train_time <<< "$entry"
        if [[ "$tier" != "$tier_name" ]]; then continue; fi
        printf "| %s | %s | %s | %s | %s | %s | %s |\n" \
            "$trace" "$codec" "$level" "$ratio" "$comp_speed" "$decomp_speed" "${train_time:-}"
    done
    echo ""
done
