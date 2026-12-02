#!/usr/bin/env bash
# Compile the in-tree plugins the fleet runs with a freshly built amxxpc, with no
# test defines, and fail on any compile error or missing output.
#
#   bash scripts/ci_compile_shipped_plugins.sh <scripting dir holding amxxpc>
#
# Outputs go to a temp dir, never into the tree. A pass here proves the sources
# compile; it is not a release build (see CLAUDE.md, ".amxx plugins").
set -euo pipefail

SCRIPTING="${1:?usage: $0 <dir holding amxxpc and amxxpc32.so>}"
SCRIPTING="$(cd "$SCRIPTING" && pwd)"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
AMXXPC="$SCRIPTING/amxxpc"

[ -x "$AMXXPC" ] || { echo "::error::amxxpc missing or not executable at $AMXXPC"; exit 1; }
[ -f "$SCRIPTING/amxxpc32.so" ] || { echo "::error::amxxpc32.so missing beside $AMXXPC"; exit 1; }

OUT="$(mktemp -d)"
[ -n "$OUT" ] && [ -d "$OUT" ] || { echo "::error::could not create a temp dir"; exit 1; }
trap 'rm -rf "$OUT"' EXIT

failed=0

# source dir (relative to the repo root) | source file | include dir relative to that source dir
compile() {
    local dir="$1" sma="$2" inc="$3"
    local name="${sma%.sma}"
    local amxx="$OUT/$name.amxx"
    local log="$OUT/$name.log"

    rm -f "$amxx"
    set +e
    (cd "$ROOT/$dir" && LD_LIBRARY_PATH="$SCRIPTING${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
        "$AMXXPC" "$sma" "-i$inc" "-o$amxx") > "$log" 2>&1
    local rc=$?
    set -e
    cat "$log"

    # amxxpc exits 0 with warnings, so a clean rc is not the whole gate: an error line,
    # a missing "Done." or an empty output each fail on their own.
    if [ "$rc" -ne 0 ] || grep -Eqi '(^|[^a-z])(fatal )?error [0-9]+' "$log" \
        || ! grep -q '^Done\.' "$log" || [ ! -s "$amxx" ]; then
        echo "::error::$dir/$sma did not compile cleanly (amxxpc rc=$rc)"
        failed=1
    else
        echo "OK: $dir/$sma -> $(wc -c < "$amxx") bytes"
    fi
}

compile plugins/dod stats_logging.sma ../include
compile plugins admin.sma include

if [ "$failed" -ne 0 ]; then
    echo "FAILED: at least one shipped in-tree plugin did not compile"
    exit 1
fi
echo "OK: shipped in-tree plugins compile with this build's amxxpc"
