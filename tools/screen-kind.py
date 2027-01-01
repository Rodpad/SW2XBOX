#!/usr/bin/env python3
"""screen-kind.py SHOT.jpg: names what a khtools screenshot shows, from a few fixed pixels of
HOME UI (v3.0.1, 1080p): plugins | grid | netloader | loader | black | other. Prints the kind and the
sampled colours. Uses ffmpeg (no Python imaging module on this Mac)."""
import subprocess, sys
W, H = 480, 270   # sampled at a quarter of 1920x1080
raw = subprocess.run(["ffmpeg", "-v", "error", "-i", sys.argv[1], "-vf", f"scale={W}:{H}",
                      "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], capture_output=True, check=True).stdout
def px(x, y):   # full-size coordinates, averaged over the 3x3 quarter-size pixels around them
    x, y = x // 4, y // 4; r = g = b = 0
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            i = ((y + dy) * W + x + dx) * 3; r += raw[i]; g += raw[i + 1]; b += raw[i + 2]
    return (r // 9, g // 9, b // 9)
# Chrome that stays put whatever the icons are (added games and 15c moved them): the "All Software" pill,
# the dock bar's grey, the dot under its current tab, the plain background at both edges; the NetLoader
# dialog dims all that and draws its panel with a rule across it. Each point within TOL of its colour.
TOL = 8
def near(c, ref, tol=TOL): return all(abs(a - b) <= tol for a, b in zip(c, ref))
pill, green, mid = px(140, 88), px(345, 74), px(960, 560)
dock = [px(652, 838), px(776, 838), px(1144, 838)]          # between the dock's icons
dot = px(836, 892)                                          # under the current tab (the grid's)
edges = [px(60, 600), px(1890, 900)]
panel = [px(450, 700), px(1450, 700)]; rule = px(960, 644); outside = px(300, 700)
bright = max(max(px(x, y)) for x in range(40, 1900, 160) for y in range(40, 1060, 160))
def red(c, lo, hi): return lo <= c[0] <= hi and c[0] - c[1] > 50 and c[0] - c[2] > 40
loader = near(mid, (19, 23, 34)) and near(pill, (19, 23, 34))
grid = (red(pill, 190, 255) and all(near(d, (44, 44, 48)) for d in dock) and dot[0] - dot[1] > 50
        and all(near(e, (24, 24, 26)) for e in edges))
netloader = (red(pill, 110, 175) and all(near(e, (15, 15, 17)) for e in edges + [outside])
             and all(near(q, (24, 24, 26)) for q in panel) and near(rule, (29, 29, 32)))
if bright < 24: kind = "black"
elif loader and bright <= 40: kind = "loader"   # the agent loop's waiting screen (r185+: navy, dim text)
elif green[1] > 180 and green[1] - green[0] > 60 and green[1] - green[2] > 30: kind = "plugins"   # kaiHEN 1.0 badge
elif grid: kind = "grid"            # "All Software" with the dock: any icons, any focus (dock or app)
elif netloader: kind = "netloader"  # the same, dimmed behind NetLoader's panel
else: kind = "other"                # a game, a prompt, anything else: remote-start presses nothing
print(kind, "pill", pill, "dock", dock[0], "dot", dot, "edges", edges[0], "panel", panel[0], "rule", rule, "brightest", bright)
