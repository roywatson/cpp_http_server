#!/usr/bin/env bash
# Measures how the event-loop model (--io events) scales with the number of
# loops, and prints a Markdown table.
#
# Usage: scripts/scaling.sh [preset] [runs] [loop counts]
#   preset       CMake preset whose build to benchmark (default: release)
#   runs         runs per measurement; the median is reported (default: 3)
#   loop counts  space-separated (default: "1 2 4 8" plus the core count)
#
# Environment (defaults in brackets): CLIENTS ["50 400"], CLIENT_PROCS [4],
# REQUESTS [200000].
#
# Every measurement is keep-alive requests to a dynamic route, so connection
# setup and TIME_WAIT don't dominate.
#
# - One ab process is single-threaded and tops out near 100k requests/s, so
#   alone it would measure itself rather than a server with many loops.
#   Each measurement runs CLIENT_PROCS ab processes at once, splitting the
#   clients and requests between them. Throughput is all their requests
#   divided by the slowest one's time.
# - The client processes share the machine with the server. On a machine
#   with N cores, loop counts near N compete with ab for CPU, so the curve
#   flattens earlier than it would with clients on another machine.
# - Loop counts are measured in rotation (1 2 4 8, 1 2 4 8, ...) rather than
#   one after another, so a change in machine load affects all of them alike.
set -euo pipefail

preset=${1:-release}
runs=${2:-3}
cores=$(sysctl -n hw.ncpu 2> /dev/null || nproc)
loop_counts=${3:-1 2 4 8 $cores}
client_counts=${CLIENTS:-50 400}
procs=${CLIENT_PROCS:-4}
requests=${REQUESTS:-200000}

binary="build/$preset/app/cpp_http_server"
if [[ ! -x $binary ]]; then
    echo "error: $binary not found; build it first: cmake --workflow --preset $preset" >&2
    exit 1
fi
command -v ab > /dev/null || { echo "error: ab (ApacheBench) not found" >&2; exit 1; }

work=$(mktemp -d)
server_pid=""
port=""
cleanup() {
    if [[ -n $server_pid ]]; then
        kill "$server_pid" 2> /dev/null || true
        wait "$server_pid" 2> /dev/null || true
    fi
    rm -rf "$work"
}
trap cleanup EXIT

# Starts the server with `$1` loops on a free port and sets `port` from its log.
start_server() {
    "$binary" --port 0 --io events --loops "$1" --no-access-log > "$work/server.log" 2>&1 &
    server_pid=$!
    for _ in $(seq 50); do
        port=$(sed -n 's|.*listening on http://127\.0\.0\.1:\([0-9]*\).*|\1|p' "$work/server.log")
        if [[ -n $port ]] && curl -s -o /dev/null "http://127.0.0.1:$port/"; then
            return
        fi
        kill -0 "$server_pid" 2> /dev/null || break
        sleep 0.1
    done
    echo "error: server didn't start; its log:" >&2
    cat "$work/server.log" >&2
    exit 1
}
stop_server() {
    kill -INT "$server_pid"
    wait "$server_pid" || true
    server_pid=""
}

# Runs `procs` ab processes at once against the server, `$1` clients in
# all, and prints "requests/s errors".
measure() {
    local clients=$1 i
    local -a pids=()
    for ((i = 1; i <= procs; i++)); do
        ab -k -q -n $((requests / procs)) -c $((clients / procs)) \
            "http://127.0.0.1:$port/hello/bench" > "$work/ab$i.txt" 2>&1 &
        pids+=($!)
    done
    # Only the ab processes: a bare `wait` would also wait for the server.
    wait "${pids[@]}" || true
    awk '
        /^Complete requests/     { complete += $3 }
        /^Time taken for tests/  { if ($5 > slowest) slowest = $5 }
        /^Non-2xx responses/     { errors += $3 }
        /^ +\(Connect: /         { gsub(/[(),]/, ""); errors += $2 + $4 + $8 }
        END { printf "%.0f %d\n", (slowest > 0 ? complete / slowest : 0), errors }
    ' "$work"/ab*.txt
}

# Results go to files named by loop count, client count and run.
for ((run = 1; run <= runs; run++)); do
    for loops in $loop_counts; do
        start_server "$loops"
        for clients in $client_counts; do
            measure "$clients" > "$work/result-$loops-$clients-$run"
        done
        stop_server
    done
done

# The median run's throughput, and the errors summed over every run.
median() {
    local loops=$1 clients=$2
    cat "$work"/result-"$loops"-"$clients"-* | sort -n |
        awk -v m=$(((runs + 1) / 2)) '{ errors += $2 } NR == m { rps = $1 }
                                      END { printf "%s %d", rps, errors }'
}

echo "## $(date -u +%Y-%m-%d): $("$binary" --version), $preset build, --io events"
echo
echo "- Machine: $(sysctl -n machdep.cpu.brand_string 2> /dev/null || uname -m)," \
     "$cores cores, $(uname -s) $(uname -r)"
echo "- Client: $procs ab processes at once, keep-alive, $requests requests per" \
     "measurement, median of $runs runs"
echo "- Load average at end: $(uptime | sed 's/.*load averages*: //')"
echo
header="| Loops |"
rule="|--:|"
for clients in $client_counts; do
    header+=" Requests/s, $clients clients | Speed-up |"
    rule+="--:|--:|"
done
echo "$header Errors |"
echo "$rule--:|"
declare -a base=()
for loops in $loop_counts; do
    row="| $loops |"
    errors=0
    i=0
    for clients in $client_counts; do
        read -r rps errs <<< "$(median "$loops" "$clients")"
        [[ -z ${base[i]+x} ]] && base[i]=$rps
        row+=" $rps | $(awk -v a="$rps" -v b="${base[i]}" 'BEGIN { printf "%.1fx", (b > 0 ? a / b : 0) }') |"
        errors=$((errors + errs))
        i=$((i + 1))
    done
    echo "$row $errors |"
done
