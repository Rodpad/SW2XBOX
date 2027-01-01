#!/bin/sh
# Prints the Switch's address: whichever of SW2X_IP, SW2_IP and the addresses in
# ~/.config/sw2/switch-ip.txt (or the file SW2_IP_FILE names; one or more, e.g. handheld and docked,
# separated by spaces or lines) has its FTP server (port 6700) answering. Exit 1 if none does.
for ip in ${SW2X_IP:-} ${SW2_IP:-} $(cat "${SW2_IP_FILE:-$HOME/.config/sw2/switch-ip.txt}" 2>/dev/null); do
  if curl -s -m 4 -o /dev/null "ftp://$ip:6700/"; then echo "$ip"; exit 0; fi
done
exit 1
