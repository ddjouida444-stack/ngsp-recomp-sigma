#!/usr/bin/env bash
# Instala o servidor de partidas do SFxT numa VPS Ubuntu (a da Oracle Cloud "Always Free" serve).
# Rodar na VPS, na pasta com sfxt_lobby.py e sfxt-lobby.service:   sudo bash instalar.sh
set -euo pipefail
PORTA=3660
[ "$(id -u)" = 0 ] || { echo "rode com sudo"; exit 1; }
command -v python3 >/dev/null || { apt-get update -y && apt-get install -y python3; }
id sfxt >/dev/null 2>&1 || useradd --system --no-create-home --shell /usr/sbin/nologin sfxt
install -d -m 755 /opt/sfxt-lobby
install -m 644 sfxt_lobby.py /opt/sfxt-lobby/sfxt_lobby.py
install -m 644 sfxt-lobby.service /etc/systemd/system/sfxt-lobby.service
# a imagem Ubuntu da Oracle vem com o iptables fechando tudo menos o SSH: libera a porta UDP do servidor
if command -v iptables >/dev/null && ! iptables -C INPUT -p udp --dport "$PORTA" -j ACCEPT 2>/dev/null; then
  iptables -I INPUT 1 -p udp --dport "$PORTA" -j ACCEPT
  if command -v netfilter-persistent >/dev/null; then netfilter-persistent save; fi
fi
if command -v ufw >/dev/null && ufw status | grep -q active; then ufw allow "$PORTA"/udp; fi
systemctl daemon-reload
systemctl enable --now sfxt-lobby
sleep 1
systemctl --no-pager status sfxt-lobby | head -5
echo
echo "Pronto. IP público desta VPS (use no servidor= do jogo):"
curl -s -4 ifconfig.me || true
echo
