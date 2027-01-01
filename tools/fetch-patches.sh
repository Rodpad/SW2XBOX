#!/bin/sh
# Fetches the public 16:9 patch database (OgXHD's wdb.dat, from icup321/XboxGraphicalPatches)
# and puts it on the Switch at sdmc:/switch/sw2xbox/patches/ over FTP. The collection has no
# licence, so it isn't in this repository: each user fetches it. SW2XBOX reads it as it is.
# Usage: tools/fetch-patches.sh [switch-ip] [ftp-port]
set -e
IP=${1:-$(sh "$(dirname "$0")/switch-ip.sh")} || { echo "Switch not answering: give its address"; exit 1; }
PORT=${2:-6700}
TMP=$(mktemp -d)
URL='https://raw.githubusercontent.com/icup321/XboxGraphicalPatches/HEAD/!OgXHD'
curl -fsSL "$URL/wdb.dat" -o "$TMP/wdb.dat"
grep -q '^:end' "$TMP/wdb.dat"
curl -s --ftp-create-dirs -T "$TMP/wdb.dat" "ftp://$IP:$PORT/switch/sw2xbox/patches/wdb.dat"
echo "wdb.dat: $(grep -c '^:' "$TMP/wdb.dat") sections on the Switch"
rm -rf "$TMP"
