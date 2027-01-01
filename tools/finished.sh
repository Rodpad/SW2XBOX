#!/bin/sh
# The agent's "finished" line, and finished.tmp's if one was left: the app's write can lose to an FTP read
# (remove then rename; hy2 and pah, 1 Jan, left "done ID ..." in finished.tmp and the old line in finished).
# Usage: finished.sh FTP_AGENT_URL   (e.g. ftp://SWITCH_IP:6700/switch/sw2xbox/agent)
curl -s -m 10 "$1/finished"
curl -s -m 10 "$1/finished.tmp" 2>/dev/null | grep "^done "
exit 0
