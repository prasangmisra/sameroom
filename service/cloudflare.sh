#!/bin/bash
# Runs Cloudflare's tool with a sign-in of its own, so the one your other
# projects use stays as it is: ./cloudflare.sh whoami
cd "$(dirname "$0")" || exit 1
export PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"
for d in "$HOME"/.nvm/versions/node/v2[0-9]*/bin; do [ -d "$d" ] && PATH="$d:$PATH"; done
if [ -d "$HOME/.wrangler" ]; then echo "~/.wrangler exists, so a separate sign-in isn't possible"; exit 1; fi
unset CLOUDFLARE_API_TOKEN CLOUDFLARE_API_KEY CLOUDFLARE_EMAIL CLOUDFLARE_ACCOUNT_ID CF_API_TOKEN CF_ACCOUNT_ID
export XDG_CONFIG_HOME="$HOME/.config/sameroom-cloudflare" WRANGLER_SEND_METRICS=false
mkdir -p "$XDG_CONFIG_HOME" && chmod 700 "$XDG_CONFIG_HOME"
exec npx --yes wrangler@4.86.0 "$@"
