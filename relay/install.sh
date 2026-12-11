#!/bin/bash
# SPDX-FileCopyrightText: (C) 2026 MKF
# SPDX-License-Identifier: MIT
#
# Installs the MKF relay on a Linux machine with systemd and Tailscale:
#
#   curl -fsSL https://raw.githubusercontent.com/denysformiga/MKF/filecopy/relay/install.sh | sudo bash
#
# Run it again to update; the pairing code is kept.

set -euo pipefail

main() {
  if [ "$(id -u)" != 0 ]; then
    echo "Rode com sudo." >&2
    exit 1
  fi
  command -v python3 >/dev/null || { echo "Instale o python3 primeiro (apt install python3)." >&2; exit 1; }
  command -v tailscale >/dev/null || echo "Aviso: o Tailscale não foi encontrado. A ponte espera por ele para funcionar."

  local ref="${MKF_REF:-filecopy}"
  install -d /opt/mkf-relay
  curl -fsSL "https://raw.githubusercontent.com/denysformiga/MKF/${ref}/relay/mkf-relay.py" -o /opt/mkf-relay/mkf-relay.py
  chmod 755 /opt/mkf-relay/mkf-relay.py

  if [ ! -f /etc/mkf-relay.json ]; then
    local token
    token=$(python3 -c 'import secrets; print(secrets.token_hex(12))')
    printf '{"token": "%s", "port": 24805}\n' "$token" > /etc/mkf-relay.json
    chmod 600 /etc/mkf-relay.json
  fi

  cat > /etc/systemd/system/mkf-relay.service <<'UNIT'
[Unit]
Description=MKF relay (Wake-on-LAN for the MKF phone app)
Wants=network-online.target tailscaled.service
After=network-online.target tailscaled.service

[Service]
ExecStart=/usr/bin/python3 /opt/mkf-relay/mkf-relay.py
Restart=always
RestartSec=5
DynamicUser=no
NoNewPrivileges=yes

[Install]
WantedBy=multi-user.target
UNIT

  systemctl daemon-reload
  systemctl enable --now mkf-relay.service
  systemctl restart mkf-relay.service
  sleep 2

  local token address
  token=$(python3 -c 'import json; print(json.load(open("/etc/mkf-relay.json"))["token"])')
  address=$(tailscale ip -4 2>/dev/null | head -n 1 || true)
  echo
  echo "Ponte do MKF instalada e ligada (inicia sozinha com o computador)."
  echo
  echo "No app MKF do celular, em Ponte, use:"
  echo "  Endereço: ${address:-<IP do Tailscale deste computador>}  (ou o nome dele no Tailscale)"
  echo "  Código:   ${token}"
  echo
  systemctl --no-pager --lines=3 status mkf-relay.service | tail -n 3 || true
}

main "$@"
