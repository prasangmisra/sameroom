#!/bin/bash
# Double-click to give the service the two parts of a Cloudflare TURN key.
# They go straight to Cloudflare and aren't kept on this computer.
cd "$(dirname "$0")" || exit 1
ask() { # secret name, what to paste
  local v=
  while [ -z "$v" ]; do read -rsp "Paste the $2 and press Return (it stays hidden): " v; echo; done
  printf %s "$v" | tr -d '[:space:]' | ./cloudflare.sh secret put "$1" || { echo "That didn't work."; read -rp "Press Return to close."; exit 1; }
}
ask TURN_KEY_ID "key ID"
ask TURN_KEY_TOKEN "API token"
read -rp "Done. Press Return to close."
