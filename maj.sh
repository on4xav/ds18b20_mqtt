#!/bin/bash
# Mise à jour automatique de ds18b20_mqtt depuis GitHub.
#
# Compare le commit installé (noté dans ds18b20_mqtt_version.txt) avec la
# branche distante. S'il y a du nouveau : récupère le dépôt, copie le script
# dans le dossier personnel, redémarre le service et écrit le fichier de version.
# Si le service ne redémarre pas, l'ancienne version est remise en place.
#
# Usage : sudo bash maj.sh [--force]
# Normalement lancé par le timer systemd ds18b20-maj.timer (voir installer.sh).

set -euo pipefail

UTILISATEUR="${UTILISATEUR:-pi}"
DEPOT="${DEPOT:-/home/$UTILISATEUR/ds18b20_mqtt}"
DEST="${DEST:-/home/$UTILISATEUR}"
BRANCHE="${BRANCHE:-main}"
SERVICE="${SERVICE:-}"   # vide = détection automatique

SCRIPT="ds18b20_mqtt.py"
CIBLE="$DEST/$SCRIPT"
FICHIER_VERSION="$DEST/ds18b20_mqtt_version.txt"

log() { echo "[maj] $*"; }
git_u() { runuser -u "$UTILISATEUR" -- git -C "$DEPOT" "$@"; }

if [ "$(id -u)" -ne 0 ]; then
    echo "À lancer avec sudo" >&2
    exit 1
fi

FORCE=0
[ "${1:-}" = "--force" ] && FORCE=1

# --- 1. Y a-t-il du nouveau ? ---------------------------------------------
git_u fetch --quiet origin "$BRANCHE"
DISTANT=$(git_u rev-parse "origin/$BRANCHE")
INSTALLE=""
if [ -f "$FICHIER_VERSION" ]; then
    INSTALLE=$(sed -n 's/^commit *: *\([0-9a-f]*\).*/\1/p' "$FICHIER_VERSION")
fi

if [ "$INSTALLE" = "$DISTANT" ] && [ "$FORCE" -eq 0 ]; then
    log "Déjà à jour (version $(cat "$DEPOT/VERSION"), commit ${DISTANT:0:7})"
    exit 0
fi
log "Mise à jour : ${INSTALLE:0:7}${INSTALLE:+ -> }${DISTANT:0:7}"

# --- 2. Récupération du dépôt (avance rapide uniquement) -------------------
if [ "$(git_u rev-parse HEAD)" != "$DISTANT" ]; then
    if ! git_u merge --ff-only --quiet "origin/$BRANCHE"; then
        log "ERREUR : le dépôt $DEPOT a des modifications locales, mise à jour annulée"
        exit 1
    fi
fi

# --- 3. Contrôle de syntaxe avant de déployer ------------------------------
if ! python3 -c 'import ast, sys; ast.parse(open(sys.argv[1]).read())' "$DEPOT/$SCRIPT"; then
    log "ERREUR : $SCRIPT contient une erreur de syntaxe, mise à jour annulée"
    exit 1
fi

# --- 4. Service à redémarrer -------------------------------------------------
if [ -z "$SERVICE" ]; then
    SERVICE=$(grep -l "$SCRIPT" /etc/systemd/system/*.service 2>/dev/null \
              | grep -v 'ds18b20-maj' | head -n 1 | xargs -r basename || true)
fi
if [ -n "$SERVICE" ] && ! systemctl cat "$SERVICE" 2>/dev/null | grep -q "$CIBLE"; then
    log "ATTENTION : le service $SERVICE ne lance pas $CIBLE"
    log "            corrigez son ExecStart, sinon la mise à jour n'aura pas d'effet"
fi

# --- 5. Copie avec sauvegarde, redémarrage, retour arrière si échec --------
GROUPE=$(id -gn "$UTILISATEUR")
[ -f "$CIBLE" ] && cp -p "$CIBLE" "$CIBLE.bak"
install -o "$UTILISATEUR" -g "$GROUPE" -m 755 "$DEPOT/$SCRIPT" "$CIBLE"
log "$SCRIPT copié dans $DEST"

if [ -n "$SERVICE" ]; then
    systemctl restart "$SERVICE"
    sleep 5
    if ! systemctl is-active --quiet "$SERVICE"; then
        log "ERREUR : $SERVICE ne tourne pas avec la nouvelle version"
        if [ -f "$CIBLE.bak" ]; then
            cp -p "$CIBLE.bak" "$CIBLE"
            systemctl restart "$SERVICE" || true
            log "Ancienne version remise en place"
        fi
        log "Voir : journalctl -u $SERVICE -n 50"
        exit 1
    fi
    log "Service $SERVICE redémarré"
else
    log "ATTENTION : aucun service systemd trouvé pour $SCRIPT, redémarrage manuel nécessaire"
fi

# --- 6. Fichier de version ---------------------------------------------------
cat > "$FICHIER_VERSION" <<EOF
version   : $(tr -d '[:space:]' < "$DEPOT/VERSION")
commit    : $DISTANT
date      : $(git_u log -1 --format=%cd --date=format:'%Y-%m-%d %H:%M' "$DISTANT")
message   : $(git_u log -1 --format=%s "$DISTANT")
installée : $(date '+%Y-%m-%d %H:%M:%S')
EOF
chown "$UTILISATEUR:$GROUPE" "$FICHIER_VERSION"
log "Version $(tr -d '[:space:]' < "$DEPOT/VERSION") installée"
