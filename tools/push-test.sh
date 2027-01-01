#!/bin/sh
# Puts a test build on the card as the one test file, agent/sw2xbox-video-test.nro (overwritten
# each time, so builds don't pile up), verified by reading it back. Nothing is written when the
# card already has it. Never while a NetLoader send (send-test.sh) is running. Usage: push-test.sh FILE.nro
IP=$("$(dirname "$0")"/switch-ip.sh) || { echo "Switch not answering"; exit 1; }
"$(dirname "$0")"/console-lock.sh check || exit 3   # the console lock (console-lock.sh)
F=ftp://$IP:6700/switch/sw2xbox/agent/sw2xbox-video-test.nro
if pgrep -x nxlink >/dev/null; then echo "a NetLoader send is running: not uploading"; exit 1; fi
if [ "$(curl -s -m 240 "$F" | shasum)" = "$(shasum < "$1")" ]; then echo "already on the card: $1"; exit 0; fi
curl -s -T "$1" "$F" && [ "$(curl -s -m 240 "$F" | shasum)" = "$(shasum < "$1")" ] && echo "verified: $1 -> agent/sw2xbox-video-test.nro"
