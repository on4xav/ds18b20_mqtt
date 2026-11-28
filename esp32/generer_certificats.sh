#!/bin/bash
# Génère ds18b20_mqtt/certificats.h : les certificats racines dont l'ESP32 a
# besoin pour vérifier le broker MQTT (TLS) et GitHub (mise à jour OTA).
#
# À lancer sur une machine Linux qui joint le broker (le Pi par exemple) :
#   bash generer_certificats.sh broker.example.com [port]
#
# Le fichier ne contient que des certificats publics (aucun secret).

set -euo pipefail

HOTE="${1:?Usage : bash generer_certificats.sh <hote_du_broker> [port]}"
PORT="${2:-8883}"
CERTS=/etc/ssl/certs
SORTIE="$(cd "$(dirname "$0")" && pwd)/ds18b20_mqtt/certificats.h"

# Racines courantes ajoutées d'office : si GitHub ou le broker changent
# d'autorité, l'ESP32 continue de les reconnaître sans repasser par l'USB.
COURANTES="ISRG_Root_X1 ISRG_Root_X2 DigiCert_Global_Root_CA DigiCert_Global_Root_G2
USERTrust_ECC_Certification_Authority USERTrust_RSA_Certification_Authority"

# Renvoie le fichier du certificat racine qui a signé la chaîne de $1:$2
racine_de() {
    local hash
    hash=$(openssl s_client -connect "$1:$2" -servername "$1" -showcerts </dev/null 2>/dev/null \
        | awk '/BEGIN CERTIFICATE/{c=""} {c=c $0 "\n"} /END CERTIFICATE/{d=c} END{printf "%s", d}' \
        | openssl x509 -noout -issuer_hash 2>/dev/null) || true
    if [ -n "$hash" ] && [ -e "$CERTS/$hash.0" ]; then
        readlink -f "$CERTS/$hash.0"
    fi
}

FICHIERS=()
for cible in "$HOTE:$PORT" "raw.githubusercontent.com:443"; do
    f=$(racine_de "${cible%:*}" "${cible##*:}")
    if [ -n "$f" ]; then
        echo "Racine de ${cible} : $(basename "$f")"
        FICHIERS+=("$f")
    else
        echo "ATTENTION : racine de ${cible} introuvable dans $CERTS" >&2
    fi
done
for nom in $COURANTES; do
    [ -e "$CERTS/$nom.pem" ] && FICHIERS+=("$(readlink -f "$CERTS/$nom.pem")")
done

if [ ${#FICHIERS[@]} -eq 0 ]; then
    echo "ERREUR : aucun certificat trouvé" >&2
    exit 1
fi

{
    echo "// Généré par generer_certificats.sh le $(date '+%Y-%m-%d')."
    echo "// Certificats racines publics (aucun secret)."
    echo "#pragma once"
    echo "static const char CERTIFICATS_CA[] = R\"PEM("
    printf '%s\n' "${FICHIERS[@]}" | sort -u | while read -r f; do
        openssl x509 -in "$f"
    done
    echo ")PEM\";"
} > "$SORTIE"

echo "$(grep -c 'BEGIN CERTIFICATE' "$SORTIE") certificats écrits dans $SORTIE"
