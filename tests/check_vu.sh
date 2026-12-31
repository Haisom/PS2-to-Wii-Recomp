#!/usr/bin/env bash
# The exact code vurecomp writes for the vector units against the runtime's interpreters: VU0 on this machine (the vector
# arithmetic), and both units on big-endian PowerPC under QEMU (the lane-by-lane one). No game data is involved.
set -euo pipefail
cd "$(dirname "$0")/.."
logs=$(mktemp -d)
trap 'rm -rf "$logs"' EXIT
export CXX=${CXX_FOR_BUILD:-c++}
names=() pids=()
check() {
    local name=$1
    shift
    python3 "$@" >"$logs/$name" 2>&1 &
    names+=("$name") pids+=($!)
}
check vu0 tests/vu0_codegen.py
check vu0-ppc tests/vu0_codegen.py --cross
check vu1-ppc tests/vu_codegen.py --cross --programs 160
status=0
for i in "${!pids[@]}"; do
    wait "${pids[$i]}" || { status=1; echo "FAILED ${names[$i]}"; tail -n 40 "$logs/${names[$i]}"; }
done
[ "$status" -eq 0 ] && echo "Passed the vector units' generated code against the interpreters on this machine and on big-endian PowerPC"
exit $status
