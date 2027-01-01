#!/bin/sh
# perf-run.sh ID [bench-run variables in the environment] ENV
#   One measured run through the agent loop (the loop must be waiting, or NetLoader open with SEND=file.nro):
#   the run's log streams to the Mac; during it `khtools monitor` samples per-core load (3 s every 10 s) and
#   an overlay screenshot is taken every 20 s; at the end a table: fps median / lowest 5 s window, per-core
#   load, guest JIT time, and the JIT slow-path breakdown (watched / devices / straddles / other per second).
#   Needs the console lock ($CONSOLE_OWNER); khtools goes through kh.sh. Pass SW2XBOX_LOOP_BLIND=1 in ENV for
#   every run but a batch's last. Example:
#     IMAGE="Dead or Alive" HDD=hdd-warmup SECS=70 sh tools/perf-run.sh pd1 "SW2XBOX_NOFRONT=1;SW2XBOX_LOOP_BLIND=1"
T=$(dirname "$0"); B=$HOME/Claude/SW2XBOX-dumps/bench
ID=$1; ENV=$2; [ -n "$ID" ] || { sed -n 2,9p "$0"; exit 1; }
sh "$T/console-lock.sh" check || exit 3
IP=$(sh "$T/switch-ip.sh") || exit 1; F=ftp://$IP:6700/switch/sw2xbox/agent
P=${STREAM_PORT:-5890}
rm -f "$B/$ID.stream" "$B/$ID.stream.stop" "$B/$ID.mon"
NOWAIT=1 STREAM=1 STREAM_PORT=$P sh "$T/bench-run.sh" "$ID" sw2xbox-video-test.nro "$ENV" || exit 1
[ -n "$SEND" ] && { sh "$T/send-test.sh" "$SEND" "$B/nx$ID.txt" || exit 1; }
sh "$T/wait-up.sh" "$B/$ID.stream" 240 || { touch "$B/$ID.stream.stop"; pkill -f "nc -l $P"; exit 1; }
end=$(( $(date +%s) + ${SECS:-150} + 20 )); n=0
while [ "$(date +%s)" -lt "$end" ]; do
  sh tools/finished.sh "$F" | grep -q "^done $ID " && break
  sh "$T/kh.sh" monitor --interval 1000 --duration 3000 --jsonl >> "$B/$ID.mon" 2>/dev/null
  [ $((n % ${SHOTMOD:-2})) = 0 ] && sh "$T/kh.sh" screenshot "$ID-$n" >/dev/null 2>&1
  n=$((n + 1)); sleep 7
done
for t in $(seq 1 ${FINWAIT:-60}); do sh tools/finished.sh "$F" | grep -q "^done $ID " && break; sleep 5; done
sh tools/finished.sh "$F" > "$B/$ID.out"; touch "$B/$ID.stream.stop"; pkill -f "nc -l $P"
echo "$ID: $(cat "$B/$ID.out")"
python3 -I - "$B/$ID.stream" "$B/$ID.mon" <<'EOF'
import json, re, statistics, sys
s = open(sys.argv[1], errors="replace").read().splitlines()
fps = [float(m.group(1)) for l in s for m in [re.search(r"hakuX-hle-fps: ([\d.]+) fps", l)] if m][1:]  # the first window is the boot
if fps: print(f"fps (5 s windows): median {statistics.median(fps):.1f}, lowest {min(fps):.1f}, n {len(fps)}")
ft = [tuple(map(float, m.groups())) for l in s for m in [re.search(r"hakuX-hle-fps: .*frame ms p50 ([\d.]+) p99 ([\d.]+) p99.9 ([\d.]+) max ([\d.]+), over 17 ms (\d+), over 34 ms (\d+)", l)] if m][1:]
if ft:   # per 5 s window; the worst window's p99 and p99.9 are the 1% / 0.1% lows
    print(f"frame ms: p50 {statistics.median(f[0] for f in ft):.1f}, worst-window p99 {max(f[1] for f in ft):.1f} "
          f"(1% low {1000 / max(f[1] for f in ft):.0f} fps), p99.9 {max(f[2] for f in ft):.1f}, max {max(f[3] for f in ft):.1f}; "
          f"over 17 ms {sum(f[4] for f in ft):.0f}, over 34 ms {sum(f[5] for f in ft):.0f}")
sl = [tuple(map(int, m.groups())) + (float(m2.group(1)), float(m2.group(2))) for l in s
      for m in [re.search(r"slow: watched (\d+), devices (\d+), straddles (\d+), other (\d+) in 2 s", l)]
      for m2 in [re.search(r"\(([\d.]+) ms/s in C\); jit \d+ blocks, ([\d.]+) ms/s", l)] if m and m2][2:]
if sl:
    avg = lambda i: sum(x[i] for x in sl) / len(sl)
    print(f"slow path per s: watched {avg(0)/2:,.0f}, devices {avg(1)/2:,.0f}, straddles {avg(2)/2:,.0f}, other {avg(3)/2:,.0f}"
          f" | in C {avg(4):.1f} ms/s | JIT compile {avg(5):.1f} ms/s")
try:
    mon = [json.loads(l) for l in open(sys.argv[2]) if l.startswith("{")]
    mon = [m for m in mon if m.get("t_ms", 0) > 500]
    if mon:
        nc = len(mon[0]["cores"])
        loads = [statistics.mean([100 * (m["cores"][c]["load"] or 0) for m in mon if m.get("ok")]) for c in range(nc)]
        print("core load % (mean of", len(mon), "samples): " + "  ".join(f"{c}:{l:.0f}" for c, l in enumerate(loads)))
except FileNotFoundError:
    pass
th = [l for l in s if "threads cpu:" in l][-3:]
for l in th: print(l[l.index("threads cpu:"):][:300])
EOF
