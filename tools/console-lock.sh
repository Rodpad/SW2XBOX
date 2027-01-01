#!/bin/sh
# The console lock: one thread uses the Switch at a time. ~/Claude/SW2XBOX-dumps/console.lock holds
# "OWNER EXPIRY-EPOCH NOTE". Every send/push/run script calls `console-lock.sh check` first and
# refuses while another owner holds an unexpired lock. Set CONSOLE_OWNER in the environment.
#   console-lock.sh take OWNER MINUTES [NOTE]   take it (refused while someone else holds it)
#   console-lock.sh release OWNER                give it back (only its owner)
#   console-lock.sh status                       who holds it, until when
#   console-lock.sh check                        exit 0 if $CONSOLE_OWNER may use the console
L=$HOME/Claude/SW2XBOX-dumps/console.lock
now=$(date +%s)
held() {   # prints the holder if the lock is held and unexpired
  [ -f "$L" ] || return 1
  read -r o e n < "$L"
  [ -n "$e" ] && [ "$e" -gt "$now" ] && echo "$o"
}
case "$1" in
take)
  [ -n "$2" ] && [ -n "$3" ] || { echo "usage: console-lock.sh take OWNER MINUTES [NOTE]"; exit 1; }
  h=$(held)
  if [ -n "$h" ] && [ "$h" != "$2" ]; then echo "console held by $h until $(date -r "$(cut -d' ' -f2 "$L")" +%H:%M)"; exit 1; fi
  echo "$2 $((now + $3 * 60)) ${4:-}" > "$L"; echo "console taken by $2 until $(date -r $((now + $3 * 60)) +%H:%M)";;
release)
  h=$(held)
  if [ -n "$h" ] && [ "$h" != "$2" ]; then echo "not released: held by $h"; exit 1; fi
  rm -f "$L"; echo "console released";;
status)
  h=$(held) && echo "held by $h until $(date -r "$(cut -d' ' -f2 "$L")" +%H:%M) ($(cut -d' ' -f3- "$L"))" || echo "free";;
check)
  h=$(held) || exit 0
  [ "$h" = "${CONSOLE_OWNER:-}" ] && exit 0
  echo "CONSOLE LOCKED by $h until $(date -r "$(cut -d' ' -f2 "$L")" +%H:%M): not touching the Switch (set CONSOLE_OWNER, or take the lock)"; exit 3;;
*) sed -n 2,9p "$0"; exit 1;;
esac
