#!/bin/bash
# Installe la mise à jour automatique de ds18b20_mqtt (à lancer une seule fois).
#
# Usage : sudo bash installer.sh [nom_du_service]
#   nom_du_service : service systemd qui lance ds18b20_mqtt.py
#                    (facultatif, détecté automatiquement sinon)

set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
    echo "À lancer avec sudo" >&2
    exit 1
fi

DEPOT=$(cd "$(dirname "$0")" && pwd)
UTILISATEUR=$(stat -c %U "$DEPOT")
DEST=$(getent passwd "$UTILISATEUR" | cut -d: -f6)
SERVICE="${1:-}"
INTERVALLE="${INTERVALLE:-6h}"

echo "Dépôt       : $DEPOT"
echo "Utilisateur : $UTILISATEUR"
echo "Destination : $DEST/ds18b20_mqtt.py"
echo "Vérification: toutes les $INTERVALLE"

cat > /etc/systemd/system/ds18b20-maj.service <<EOF
[Unit]
Description=Mise à jour de ds18b20_mqtt depuis GitHub
Wants=network-online.target
After=network-online.target

[Service]
Type=oneshot
Environment=UTILISATEUR=$UTILISATEUR
Environment=DEPOT=$DEPOT
Environment=DEST=$DEST
Environment=SERVICE=$SERVICE
ExecStart=/bin/bash $DEPOT/maj.sh
EOF

cat > /etc/systemd/system/ds18b20-maj.timer <<EOF
[Unit]
Description=Vérification périodique des mises à jour de ds18b20_mqtt

[Timer]
OnBootSec=5min
OnUnitActiveSec=$INTERVALLE
RandomizedDelaySec=5min

[Install]
WantedBy=timers.target
EOF

systemctl daemon-reload
systemctl enable --now ds18b20-maj.timer
echo
echo "Première installation…"
UTILISATEUR="$UTILISATEUR" DEPOT="$DEPOT" DEST="$DEST" SERVICE="$SERVICE" \
    bash "$DEPOT/maj.sh" --force
echo
systemctl list-timers ds18b20-maj.timer --no-pager
