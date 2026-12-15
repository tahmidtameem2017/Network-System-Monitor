#!/bin/bash
# Phase 2 demo: two collectors, two sealed-reply clients, a threaded center,
# a speed test every third tick, and a kill to trigger the miss-3 flag.
#
# Run from the project directory:  ./demo.sh
#
# Optional environment variables:
#   DEMO_DIR=/tmp/nwm-demo2   working directory
#   PORT1=9000 PORT2=9001     client ports
#   IP=127.0.0.1              address the center probes
#   INTERVAL=2                probe interval in seconds

set -u
cd "$(dirname "$0")"

DIR=${DEMO_DIR:-/tmp/nwm-demo2}
PORT1=${PORT1:-9000}
PORT2=${PORT2:-9001}
IP=${IP:-127.0.0.1}
INTERVAL=${INTERVAL:-2}

COLLECT1=
COLLECT2=
CLIENT1=
CLIENT2=
CENTER=
TAIL=

cleanup() {
    [ -n "$TAIL" ]     && kill -TERM "$TAIL"     2>/dev/null && wait "$TAIL"     2>/dev/null
    [ -n "$CENTER" ]   && kill -TERM "$CENTER"   2>/dev/null && wait "$CENTER"   2>/dev/null
    [ -n "$CLIENT1" ]  && kill -TERM "$CLIENT1"  2>/dev/null && wait "$CLIENT1"  2>/dev/null
    [ -n "$CLIENT2" ]  && kill -TERM "$CLIENT2"  2>/dev/null && wait "$CLIENT2"  2>/dev/null
    [ -n "$COLLECT1" ] && kill -TERM "$COLLECT1" 2>/dev/null && wait "$COLLECT1" 2>/dev/null
    [ -n "$COLLECT2" ] && kill -TERM "$COLLECT2" 2>/dev/null && wait "$COLLECT2" 2>/dev/null
}
trap cleanup EXIT INT TERM

say() {
    printf '\n'
    printf '==============================================================\n'
    printf '%s\n' "$*"
    printf '==============================================================\n'
}

rm -rf "$DIR"
mkdir -p "$DIR/c1" "$DIR/c2"

say "0. Build (needs libsodium-dev and pthreads)"
if [ ! -f keys.h ]; then
    ./keygen.sh
fi
make -s all || exit 1
printf 'built: build/lw-collectd build/lw-client build/lw-center\n'

say "1. Two collectors write health.txt every ${INTERVAL}s"
./build/lw-collectd "$DIR/c1" "$INTERVAL" > "$DIR/collect1.log" 2>&1 & COLLECT1=$!
./build/lw-collectd "$DIR/c2" "$INTERVAL" > "$DIR/collect2.log" 2>&1 & COLLECT2=$!
sleep 2
cat "$DIR/c1/health.txt"

say "2. Two clients listen on $PORT1 and $PORT2; replies are sealed"
./build/lw-client "$PORT1" "$DIR/c1/health.txt" > "$DIR/client1.log" 2>&1 & CLIENT1=$!
./build/lw-client "$PORT2" "$DIR/c2/health.txt" > "$DIR/client2.log" 2>&1 & CLIENT2=$!
sleep 1
tail -n 1 "$DIR/client1.log"
tail -n 1 "$DIR/client2.log"

say "3. Center probes both clients every ${INTERVAL}s; speed test every 3rd tick"
say "   Watch RTT, throughput, CPU/MEM/DISK/TCP and the per-client table."
CENTER_LOG="$DIR/center.log"
: > "$CENTER_LOG"
./build/lw-center -i "$INTERVAL" -c "$IP:$PORT1" -c "$IP:$PORT2" \
    > "$CENTER_LOG" 2>&1 & CENTER=$!
tail -n +1 -f "$CENTER_LOG" & TAIL=$!

# Let a few probes and one speed test happen, then kill client 2.
sleep $((INTERVAL * 4))
say "4. Killing the client on port $PORT2 to demonstrate miss-3 flagging"
kill -TERM "$CLIENT2" 2>/dev/null || true
wait "$CLIENT2" 2>/dev/null || true
CLIENT2=

sleep $((INTERVAL * 4))
say "5. After three failed probes the dead client is flagged DEAD (3 miss)"
printf 'The other client keeps reporting normally.\n'

say "6. Stop everything cleanly"
kill -TERM "$CENTER" 2>/dev/null || true
wait "$CENTER" 2>/dev/null || true
CENTER=
[ -n "$TAIL" ] && kill -TERM "$TAIL" 2>/dev/null || true
[ -n "$TAIL" ] && wait "$TAIL" 2>/dev/null || true
TAIL=
kill -TERM "$CLIENT1" 2>/dev/null || true
wait "$CLIENT1" 2>/dev/null || true
CLIENT1=
kill -TERM "$COLLECT1" "$COLLECT2" 2>/dev/null || true
wait "$COLLECT1" 2>/dev/null || true
wait "$COLLECT2" 2>/dev/null || true
COLLECT1=
COLLECT2=
trap - EXIT INT TERM

printf '\nDemo complete. Logs and health files are in %s\n' "$DIR"
printf 'Center log: %s/center.log\n' "$DIR"
