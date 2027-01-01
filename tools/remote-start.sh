#!/bin/sh
# remote-start.sh: opens hbmenu's NetLoader from the Mac with kaihen-remote-devtools, so a run can be
# sent with nobody at the console. Needs the console lock (via kh.sh). Looks first (screen-kind.py) and presses only
# on a screen it knows: kaiHEN's Plugins screen (B, then UP, Y) or the HOME UI software grid (UP, Y).
# It never presses A, HOME or CAPTURE; anything else (a game, a "close software" prompt, a dialog)
# stops it with nothing pressed. Checks the result and disconnects the virtual controller.
# Exit 0 NetLoader open, 4 the agent loop is already waiting (send a request instead), 2 stopped.
T=$(dirname "$0"); K="python3 -I $T/screen-kind.py"; D=$HOME/Claude/SW2XBOX-dumps/devtools
look() { n=rs-$(date +%H%M%S)-$1; sh "$T/kh.sh" screenshot "$n" >/dev/null || exit 2; $K "$D/$n.jpg" | cut -d' ' -f1; echo "  ($1: $D/$n.jpg)" >&2; }
press() { sh "$T/kh.sh" input "$@" >/dev/null || { sh "$T/kh.sh" input disconnect >/dev/null; exit 2; }; }
done_() { sh "$T/kh.sh" input disconnect >/dev/null 2>&1; echo "$1"; exit "$2"; }
# the loop's heartbeat first: ticking = the loop waits, whatever its screen shows (it has text since r181)
IP=$(sh "$T/switch-ip.sh"); hb() { curl -s -m 10 "ftp://$IP:6700/switch/sw2xbox/agent/heartbeat" | cut -d' ' -f1; }
# it moves about every 2.3 s and can start late after a run: three looks, 6 s apart (18 s)
h1=$(hb); for t in 1 2 3; do sleep 6; h2=$(hb)
  [ -n "$h2" ] && [ -n "$h1" ] && [ "$h1" != "$h2" ] && { echo "the agent loop is waiting (heartbeat $h1 -> $h2): send a request, no NetLoader needed"; exit 4; }
  h1=$h2; done
k=$(look start)
case "$k" in
netloader) echo "NetLoader is already open"; exit 0;;
black)
  IP=$(sh "$T/switch-ip.sh"); hb() { curl -s -m 10 "ftp://$IP:6700/switch/sw2xbox/agent/heartbeat" | cut -d' ' -f1; }
  h1=$(hb); sleep 3; h2=$(hb)
  [ -n "$h1" ] && [ -n "$h2" ] && [ "$h1" != "$h2" ] &&
    { echo "the agent loop is waiting (heartbeat): send a request, no NetLoader needed"; exit 4; }
  echo "black screen but no agent heartbeat: not pressing"; exit 2;;
loader)   # our own loop's waiting screen: its heartbeat can start late after a run: 30 s more of looks
  h1=$(hb); for t in 1 2 3 4 5; do sleep 6; h2=$(hb)
    [ -n "$h2" ] && [ -n "$h1" ] && [ "$h1" != "$h2" ] && { echo "the loader waits (heartbeat $h1 -> $h2): send a request"; exit 4; }
    h1=$h2; done
  echo "the loader's waiting screen, but its heartbeat doesn't move in 48 s ('$h1'): not pressing"; exit 2;;
plugins)
  press B 1000; k=$(look afterB)
  [ "$k" = grid ] || done_ "after B the screen is '$k', not the grid: stopped" 2;;
grid) ;;
*) echo "unknown screen ('$k'): nothing pressed"; exit 2;;
esac
press UP 700 Y 1500
k=$(look afterY)
[ "$k" = netloader ] && done_ "NetLoader is open" 0
done_ "after UP, Y the screen is '$k', not NetLoader: stopped" 2
