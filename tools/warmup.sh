#!/bin/sh
# warmup.sh "GAME NAME PART" [MINUTES] [PRESS]: an unattended run that lets a game's intro and
# attract demo play, so every pipeline they use is recorded (appended to the title's record each
# second) and compiled into the pipeline cache (saved at the run's clean end). The next boot
# prebuilds them before the game starts. Runs on a scratch hard disk (hdd-warmup): no save of
# the player's is read or written. PRESS (SW2XBOX_PRESS) only if a game needs input to reach its demo.
# Needs the agent loop on the console; EXPECT=build.nro checks the card's build.
[ -n "$1" ] || { echo 'usage: warmup.sh "GAME NAME PART" [MINUTES] [PRESS]'; exit 1; }
cd "$(dirname "$0")/.." || exit 1
ID=warm-$(date +%H%M)
IMAGE="$1" HDD=hdd-warmup SECS=$(( ${2:-10} * 60 )) PRESS="$3" STREAM=1 STREAM_PORT=5730 \
  sh tools/bench-run.sh "$ID" sw2xbox-video-test.nro "SW2XBOX_NOMODS=1"
L=$HOME/Claude/SW2XBOX-dumps/bench/$ID.log
echo "pipelines made: $(grep -ac 'inplace\|built' "$L") log lines; cache: $(grep -a 'pipeline cache saved' "$L" | tail -1)"
