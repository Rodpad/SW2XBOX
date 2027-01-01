#!/bin/sh
# loop-exit.sh [ID]: asks the waiting agent loop to exit to the homebrew menu (request action "exit"),
# so the last run of a batch leaves the homebrew menu up, not the black waiting screen. Needs the lock.
# Exit 0 when the loop answered "done ID exiting", 1 otherwise.
T=$(dirname "$0"); "$T/console-lock.sh" check || exit 3
ID=${1:-exit-$(date +%H%M%S)}
IP=$(sh "$T/switch-ip.sh") || exit 1
F=ftp://$IP:6700/switch/sw2xbox/agent; D=/switch/sw2xbox/agent; R=$HOME/Claude/SW2XBOX-dumps/bench/request-exit.json
printf '{"id": "%s", "action": "exit"}\n' "$ID" > "$R"
curl -s -T "$R" "$F/request.json.new" && curl -s "$F/request.json.new" | cmp -s - "$R" || { echo "request upload failed"; exit 1; }
curl -s "$F/" -Q "DELE $D/request.json" -o /dev/null 2>&1; curl -s "$F/" -Q "RNFR $D/request.json.new" -Q "RNTO $D/request.json" -o /dev/null
for t in $(seq 1 20); do sh tools/finished.sh "$F" | grep -q "^done $ID exiting" && { echo "loop exited ($ID)"; exit 0; }; sleep 2; done
echo "no 'done $ID exiting' after 40 s: $(sh tools/finished.sh "$F")"; exit 1
