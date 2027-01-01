#!/usr/bin/env python3
"""Summarise a SW2XBOX run log's pace lines over the benchmark window.
Usage: bench.py video.log START END   (seconds after "scripted presses")
       bench.py video.log take        (the replayed take: "replay: take begins" to "take ends")"""
import re, sys
log = sys.argv[1]
take = sys.argv[2] == "take"
a = b = None
if not take:
    a, b = float(sys.argv[2]), float(sys.argv[3])
t0 = None; rows = []; lo = hi = None
lines = open(log, errors="replace").read().splitlines()
for line in lines:
    m = re.match(r"\[\s*([\d.]+)\]", line)
    if not m: continue
    t = float(m.group(1))
    if take:
        if "replay: take begins" in line: lo = t
        if "replay: take ends" in line: hi = t
    elif t0 is None and "scripted presses" in line:
        t0 = t
if take:
    if lo is None: print("no take in the log"); sys.exit(1)
    t0, a, b = 0.0, lo, hi if hi else 1e9
for line in lines:
    m = re.match(r"\[\s*([\d.]+)\]", line)
    if not m or t0 is None: continue
    t = float(m.group(1))
    if "pace: FPS" in line and a <= t - t0 <= b + (5 if take else 0):
        g = lambda k: float(re.search(k + r" ([\d.]+)", line).group(1))
        rows.append((g("FPS"), g("1% low"), g("max"), g(r"\| frame")))
if not rows: print("no pace lines in the window"); sys.exit(1)
n = len(rows)
print("window %g-%g s: %d samples | avg fps %.1f (min %.1f) | 1%% low avg %.1f min %.1f | max frame %.1f ms"
      % (a, b, n, sum(r[0] for r in rows)/n, min(r[0] for r in rows), sum(r[1] for r in rows)/n,
         min(r[1] for r in rows), max(r[2] for r in rows)))
