#!/bin/sh
set -eu

BIN=${1:?driveranalyzer binary}
BUNDLE=${2:?evidence bundle directory}
INCOMPLETE=${3:?incomplete bundle directory}
SCENARIO=${4:?scenario file}

TMP_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/kernelscope-cli.XXXXXX")
trap 'rm -rf "$TMP_ROOT"' EXIT HUP INT TERM

fail() {
    echo "cli test failed: $*" >&2
    exit 1
}

expect_contains() {
    file=$1
    needle=$2
    grep -Fq -- "$needle" "$file" || fail "$(basename "$file") missing: $needle"
}

"$BIN" --help >"$TMP_ROOT/help.txt"
expect_contains "$TMP_ROOT/help.txt" "Usage: driveranalyzer"
expect_contains "$TMP_ROOT/help.txt" "analyze files"

"$BIN" analyze files "$BUNDLE" --host fixture-host --format json \
    >"$TMP_ROOT/snapshot.json"
expect_contains "$TMP_ROOT/snapshot.json" '"schema_version": "driveranalyzer/2"'
expect_contains "$TMP_ROOT/snapshot.json" '"status": "ok"'
expect_contains "$TMP_ROOT/snapshot.json" '"host": "fixture-host"'
expect_contains "$TMP_ROOT/snapshot.json" '"driver_log_error"'
expect_contains "$TMP_ROOT/snapshot.json" '"driver_unbound"'
if grep -Fq -- '"source_unavailable"' "$TMP_ROOT/snapshot.json"; then
    fail "complete fixture unexpectedly reported source_unavailable"
fi

"$BIN" analyze files "$INCOMPLETE" --format json >"$TMP_ROOT/partial.json"
expect_contains "$TMP_ROOT/partial.json" '"source_unavailable"'
expect_contains "$TMP_ROOT/partial.json" '"ok": false'

"$BIN" analyze demo --format yaml >"$TMP_ROOT/demo.yaml"
expect_contains "$TMP_ROOT/demo.yaml" "schema_version:"
expect_contains "$TMP_ROOT/demo.yaml" "driver_log_error"

"$BIN" analyze demo --format csv >"$TMP_ROOT/demo.csv"
expect_contains "$TMP_ROOT/demo.csv" "severity,code,target,message"
expect_contains "$TMP_ROOT/demo.csv" "driver_log_error"

"$BIN" run "$SCENARIO" --out "$TMP_ROOT/run.json"
expect_contains "$TMP_ROOT/run.json" '"status": "ok"'
expect_contains "$TMP_ROOT/run.json" '"name": "driver-stack-check"'
expect_contains "$TMP_ROOT/run.json" '"index": 4'
expect_contains "$TMP_ROOT/run.json" '"ok": true'

"$BIN" report "$TMP_ROOT/run.json" --format md --out "$TMP_ROOT/run.md"
expect_contains "$TMP_ROOT/run.md" "# driveranalyzer report"
"$BIN" report "$TMP_ROOT/run.json" --format csv --out "$TMP_ROOT/run.csv"
expect_contains "$TMP_ROOT/run.csv" "severity,code,target,message"
expect_contains "$TMP_ROOT/run.csv" "driver_log_error"

if "$BIN" analyze files "$BUNDLE" --format xml \
    >"$TMP_ROOT/error.json" 2>"$TMP_ROOT/error.txt"; then
    fail "invalid output format unexpectedly succeeded"
fi
expect_contains "$TMP_ROOT/error.json" '"status":"error"'
expect_contains "$TMP_ROOT/error.json" "invalid value 'xml'"

echo "all kernelscope CLI tests passed"
