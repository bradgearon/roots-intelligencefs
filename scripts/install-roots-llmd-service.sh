#!/usr/bin/env bash
# Install a persistent WSL/Linux systemd broker, running as the current user.
set -euo pipefail
if (( EUID == 0 )); then echo 'Run this as your normal Linux user (not sudo).'; exit 1; fi
repo=${1:-$(cd "$(dirname "$0")/.." && pwd)}
source_file="$repo/src/roots-llmd.py"
[[ -f "$source_file" ]] || { echo "Missing $source_file" >&2; exit 1; }
[[ $(ps -p 1 -o comm=) == systemd ]] || { echo 'Systemd is not PID 1. Enable [boot] systemd=true in /etc/wsl.conf, then wsl --shutdown from Windows.' >&2; exit 1; }
uid=$(id -u)
# Reject unusual home paths rather than interpolate unsafe unit syntax.
[[ "$HOME" =~ ^/[a-zA-Z0-9_./-]+$ ]] || { echo 'Unsupported home directory path' >&2; exit 1; }
service="roots-llmd-${uid}.service"
runtime="roots-intelligence-${uid}"
lib="$HOME/.local/lib/roots-intelligence"
conf="$HOME/.config/roots-intelligence"
mkdir -p "$lib" "$conf"
chmod 700 "$lib" "$conf"
# Stop only our own managed service before replacing its source.
if systemctl is-active --quiet "$service"; then sudo systemctl stop "$service"; fi
install -m 600 "$source_file" "$lib/roots-llmd.py"
install -m 600 "$repo/src/roots_native.py" "$lib/roots_native.py"
if [[ ! -e "$conf/llmd.env" ]]; then
    (umask 077; cat > "$conf/llmd.env" <<'ENV'
ROOTS_LLM_PORT=18081
ROOTS_LLM_N_PREDICT=32
ROOTS_LLM_TIMEOUT=45
ENV
    )
fi
unit=$(mktemp)
trap 'rm -f "$unit"' EXIT
cat > "$unit" <<UNIT
[Unit]
Description=Roots IntelligenceFS broker (UID $uid)
After=network.target

[Service]
Type=simple
User=$uid
RuntimeDirectory=$runtime
RuntimeDirectoryMode=0700
UMask=0077
Environment=ROOTS_LLM_PORT=18081 ROOTS_LLM_N_PREDICT=32 ROOTS_LLM_TIMEOUT=45
EnvironmentFile=-$conf/llmd.env
ExecStart=/usr/bin/python3 -u $lib/roots-llmd.py --socket /run/$runtime/llm.sock --port \${ROOTS_LLM_PORT} --n-predict \${ROOTS_LLM_N_PREDICT} --timeout \${ROOTS_LLM_TIMEOUT}
Restart=on-failure
RestartSec=2
NoNewPrivileges=true

[Install]
WantedBy=multi-user.target
UNIT
sudo install -m 644 "$unit" "/etc/systemd/system/$service"
sudo systemctl daemon-reload
sudo systemctl enable --now "$service"
for i in {1..50}; do [[ -S "/run/$runtime/llm.sock" ]] && break; sleep 0.1; done
if [[ ! -S "/run/$runtime/llm.sock" ]]; then
    echo 'Broker socket did not appear; inspect the journal:' >&2
    sudo journalctl -u "$service" -n 40 --no-pager
    exit 1
fi
printf '\nBroker installed and enabled: %s\n' "$service"
printf 'Use the rebuilt client with: unset ROOTS_LLM_SOCKET\n'
printf 'For older clients: export ROOTS_LLM_SOCKET=/run/%s/llm.sock\n' "$runtime"
printf 'Configuration: %s/llmd.env\nLogs: journalctl -u %s -f (sudo if needed)\n' "$conf" "$service"
echo 'Native mode starts its own worker on demand; fixed-port mode still requires llama-server. No backend request was sent.'
