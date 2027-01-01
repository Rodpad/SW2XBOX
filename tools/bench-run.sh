#!/bin/sh
# bench-run.sh ID NRO-ON-CARD [EXTRA-ENV] : one self-stopping benchmark run through the agent loop.
# Env: IMAGE (the disc image whose name contains it; default Halo), PRESS (SW2XBOX_PRESS), STREAM=1 (log over TCP to ID.stream), SYNC=1 (SW2XBOX_SYNCLOG: each log line flushed, for crash hunts; it costs ~10% fps), SECS (default 150), HDD (default hdd-test3), SW2X_IP (default: whichever of .168/.26 answers, tools/switch-ip.sh).
# Waits for agent/finished to change, then fetches video.log to ~/Claude/SW2XBOX-dumps/bench/ID.log
# and the run's screenshots to ~/Claude/SW2XBOX-dumps/ID/.
ID=$1; NRO=$2; X=$3
"$(dirname "$0")"/console-lock.sh check || exit 3   # the console lock (console-lock.sh)
# EXPECT=file.nro: the card's test file must be that build, before the run and after it (a run of
# another build is reported, not counted)
card_is() { [ "$(curl -s -m 240 "ftp://$IP:6700/switch/sw2xbox/agent/sw2xbox-video-test.nro" | shasum)" = "$(shasum < "$1")" ]; }
IP=$(dirname "$0")/switch-ip.sh; IP=$($IP) || { echo "Switch not answering"; exit 1; }
F=ftp://$IP:6700/switch/sw2xbox/agent; D=/switch/sw2xbox/agent; G=ftp://$IP:6700/switch/sw2xbox
S=$HOME/Claude/SW2XBOX-dumps/bench; mkdir -p "$S"
if [ -n "$EXPECT" ] && ! card_is "$EXPECT"; then echo "WRONG BUILD on the card before $ID (not $EXPECT)"; exit 2; fi
# STREAM=1: the run's log also streams over TCP to this Mac (SW2XBOX_LOGSTREAM), into ID.stream:
# every line up to a crash, no NetLoader needed
if [ -n "$STREAM" ]; then
  MYIP=$(ipconfig getifaddr en0); SP=${STREAM_PORT:-5600}
  if lsof -nP -iTCP:$SP -sTCP:LISTEN >/dev/null 2>&1; then echo "port $SP already has a listener (an old run's?): pick another STREAM_PORT"; exit 1; fi
  (while :; do nc -l $SP >> "$S/$ID.stream" 2>&1; [ -f "$S/$ID.stream.stop" ] && break; done </dev/null >/dev/null 2>&1 &)   # the app reconnects after a dock/undock
  X="${X:+$X;}SW2XBOX_LOGSTREAM=$MYIP:$SP"
fi
ENV="SW2XBOX_DISPLAY=${DISPLAY_MODE:-keep};SW2XBOX_IMAGE=${IMAGE:-Halo};SW2XBOX_HDD=sdmc:/switch/sw2xbox/${HDD:-hdd-test3}${SYNC:+;SW2XBOX_SYNCLOG=1}${PRESS:+;SW2XBOX_PRESS=$PRESS}${X:+;$X}"
# MENU=1: a hand-play run, whose + and - go back to hbmenu instead of the agent loop
printf '{"id": "%s", "nro": "%s", "seconds": %s, "idle": 0, "osd": 1, "menu": %s, "smc": "%s", "env": "%s"}\n' "$ID" "$NRO" "${SECS:-150}" "${MENU:-0}" "${SMC:-watch}" "$ENV" > "$S/request.json"
L0=$(curl -s -m 10 "$F/" | grep -a " finished$")
curl -s -T "$S/request.json" "$F/request.json.new" && curl -s "$F/request.json.new" | cmp - "$S/request.json" &&
  curl -s "$F/" -Q "DELE $D/request.json" -o /dev/null; curl -s "$F/" -Q "RNFR $D/request.json.new" -Q "RNTO $D/request.json" -o /dev/null
[ -n "$NOWAIT" ] && exit 0
sleep 40
# the finished file names the run ("done ID ..."): its listing's minute-resolution time can't tell two runs apart
for i in $(seq 1 90); do sh tools/finished.sh "$F" | grep -q "^done $ID " && break; sleep 10; done; sleep 2
sh tools/finished.sh "$F"
curl -s -m 90 "$G/video.log" -o "$S/$ID.log"
# no finish line: the run stopped without a word (a crash, a sleep): both of the card's logs kept,
# the stream's tail being unreliable (silent-stops.md)
if ! sh tools/finished.sh "$F" | grep -q "^done $ID "; then
  echo "NO FINISH for $ID: card logs kept as $ID.log and $ID.prev.log"
  curl -s -m 90 "$G/previous-video.log" -o "$S/$ID.prev.log"
fi
mkdir -p "$HOME/Claude/SW2XBOX-dumps/$ID"
for s in 10 25 40 55 70 85 100 115 130 145 $(echo "$SHOTS" | tr , " ") 900 901 902; do curl -s -m 30 "$G/shot-$s.bmp" -o "$HOME/Claude/SW2XBOX-dumps/$ID/s$s.bmp" || true; done
if [ -n "$EXPECT" ] && ! card_is "$EXPECT"; then echo "WRONG BUILD on the card after $ID (not $EXPECT): not counted"; fi
