#!/bin/sh
# kh.sh: khtools (kaihen-remote-devtools) with the console lock rule.
#   kh.sh list | monitor ... | screenshot [name] | input ... | cpu    (any khtools command)
# Commands that touch the console (everything but help/config) need the lock: they run only while
# `console-lock.sh check` passes for $CONSOLE_OWNER. An unlocked console is NOT taken implicitly:
# take it first (console-lock.sh take OWNER MINUTES NOTE) so nobody else starts meanwhile.
# Screenshots go to ~/Claude/SW2XBOX-dumps/devtools/ (never into the repo). Set KH_CONSOLE to
# override the saved console address for one call.
T=$(dirname "$0")
D=$HOME/Claude/SW2XBOX-dumps/devtools
mkdir -p "$D"
case "$1" in
""|-h|--help|help|config) exec khtools "$@";;
esac
if [ -z "$(sh "$T/console-lock.sh" status | grep '^held by')" ]; then
  echo "kh.sh: take the console lock first (console-lock.sh take OWNER MINUTES NOTE)"; exit 3
fi
sh "$T/console-lock.sh" check || exit 3
C=${KH_CONSOLE:+--console $KH_CONSOLE}
if [ "$1" = screenshot ]; then
  shift; exec khtools $C screenshot "$D/${1:-shot-$(date +%Y%m%d-%H%M%S)}.jpg"
fi
exec khtools $C "$@"
