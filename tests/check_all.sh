#!/usr/bin/env bash
# Every public check, side by side. docker/Dockerfile has the tools they need.
set -uo pipefail
cd "$(dirname "$0")/.."
logs=$(mktemp -d)
trap 'rm -rf "$logs"' EXIT
names=() pids=()
check() {
    local name=$1
    shift
    "$@" >"$logs/$name.log" 2>&1 &
    names+=("$name") pids+=($!)
}
check converter python3 -m tools.check --suite converter --cxx "${CXX_FOR_BUILD:-g++}"
check tools python3 -m unittest discover -s tests/tools
check runtime python3 -m tools.check --suite runtime --cxx "${CXX_FOR_BUILD:-g++}"
check powerpc bash tests/check_powerpc.sh
check runtime-suite bash tests/check_runtime.sh
check processor bash tests/check_ee.sh
check vector-code bash tests/check_vu.sh
check sd-cache bash tests/check_sd_cache.sh
check wii-link bash tests/check_wii_link.sh
check wii-port bash tests/check_wii_port.sh
status=0
for i in "${!pids[@]}"; do
    if wait "${pids[$i]}"; then
        echo "passed  ${names[$i]}: $(tail -n 1 "$logs/${names[$i]}.log")"
    else
        status=1
        echo "FAILED  ${names[$i]}"
        tail -n 40 "$logs/${names[$i]}.log"
    fi
done
exit $status
