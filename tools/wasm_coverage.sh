#!/usr/bin/env bash
# tools/wasm_coverage.sh -- merge and report wasm coverage.
#
# The wasm unit tests are instrumented with LLVM source-based coverage when
# the `wasm` preset is configured (NIMRTC_WASM_COVERAGE=ON).  Each run writes
# a .profraw file into build-wasm/coverage through a NodeFS mount
# (tests/wasm/coverage_pre.js); this script merges them and renders an lcov
# report with the emsdk's llvm-profdata / llvm-cov.
#
# Usage:
#   ./tools/wasm_coverage.sh           # run the tests, then report
#   ./tools/wasm_coverage.sh --no-run  # report the profiles already there
#
# Output: build-wasm/coverage/wasm-lcov.info
set -euo pipefail

BUILD_DIR=build-wasm
RUN=1
for arg in "$@"; do
    case "$arg" in
        --no-run) RUN=0 ;;
        --build-dir=*) BUILD_DIR="${arg#--build-dir=}" ;;
        *) echo "unknown argument: $arg" >&2; exit 2 ;;
    esac
done

# The llvm tools ship with emsdk, not with the system PATH.
LLVM_BIN=""
for candidate in "${EMSDK:-}/upstream/bin" /opt/emsdk/upstream/bin; do
    if [ -x "$candidate/llvm-cov" ]; then LLVM_BIN="$candidate"; break; fi
done
if [ -z "$LLVM_BIN" ] && command -v llvm-cov >/dev/null; then
    LLVM_BIN="$(dirname "$(command -v llvm-cov)")"
fi
if [ -z "$LLVM_BIN" ]; then
    echo "llvm-cov not found: activate emsdk or add its upstream/bin to PATH" >&2
    exit 1
fi

COV_DIR="$BUILD_DIR/coverage"
mkdir -p "$COV_DIR"

# NIMRTC_COV_DIR is what coverage_pre.js mounts inside the wasm FS.
export NIMRTC_COV_DIR="$(cd "$COV_DIR" && pwd)"

if [ "$RUN" = 1 ]; then
    rm -f "$COV_DIR"/*.profraw
    ctest --test-dir "$BUILD_DIR" -R "wasm_test_" --output-on-failure
fi

shopt -s nullglob
PROFRAW=("$COV_DIR"/*.profraw)
shopt -u nullglob
if [ "${#PROFRAW[@]}" -eq 0 ]; then
    echo "no .profraw files in $COV_DIR -- were the tests built with NIMRTC_WASM_COVERAGE=ON?" >&2
    exit 1
fi

PROFDATA="$COV_DIR/wasm.profdata"
"$LLVM_BIN/llvm-profdata" merge -o "$PROFDATA" "${PROFRAW[@]}"

# One lcov record per instrumented test binary (the .wasm llvm-cov reads).
LCOV="$COV_DIR/wasm-lcov.info"
: > "$LCOV"
for wasm in "$BUILD_DIR"/tests/wasm/wasm_test_*.wasm; do
    # Drop the vendored gtest sources and the test drivers themselves: the
    # number is meant to say how much of NimRTC's *library* code the wasm
    # suites exercise, and a test file is 100 % covered by construction.
    "$LLVM_BIN/llvm-cov" export "$wasm" --instr-profile="$PROFDATA" --format=lcov |
        grep -v -E '^SF:.*(third_party|/tests/|\\tests\\)' >> "$LCOV"
done

echo "wasm coverage -> $LCOV"
