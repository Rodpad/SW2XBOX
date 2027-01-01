B=~/Claude/SW2XBOX-dumps/bench; cd ~/Claude/SW2XBOX
for i in 1 2; do
  PRESS="25-70/3:A" SECS=85 sh tools/bench-run.sh bm$i sw2xbox-video-r136.nro "SW2XBOX_REPLAY=sdmc:/switch/sw2xbox/agent/rec-2.bin" > $B/bm$i.out 2>&1
  if grep -q "done bm$i" $B/bm$i.out; then echo "bm$i done"; else echo "bm$i: no finish (crash?)"; break; fi
done
