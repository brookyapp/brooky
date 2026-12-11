#!/bin/bash
# make-signing-cert.sh — makes the certificate the app is signed with until
# there is a Developer ID (docs/design.md, §9). Run once per Mac: `make
# signing-cert`.
#
# An ad-hoc signature is different for every build, and macOS remembers its
# permissions (microphone, System Audio Recording) by signature, so it would
# ask again after every update. A certificate of our own stays the same from
# build to build, and with it the permissions do too. macOS does not trust it
# for Gatekeeper; it only has to stay the same.
#
# It lives in a keychain of its own. That keychain's password is not a secret:
# the keychain holds nothing but this key, which only signs Brooky.
#
#   make-signing-cert.sh           make it if it is not there yet
#   make-signing-cert.sh --unlock  unlock its keychain for codesign
#   make-signing-cert.sh --export FILE  write the key and certificate to FILE
#                                       (.p12, password "brooky"), for a backup
#   make-signing-cert.sh --import FILE  bring such a backup into this Mac

set -euo pipefail

NAME="Brooky Local Signing"
KEYCHAIN="$HOME/Library/Keychains/brooky-signing.keychain-db"
PASSWORD="brooky-local"
P12_PASSWORD="brooky"

unlock() { security unlock-keychain -p "$PASSWORD" "$KEYCHAIN"; }

has_identity() {
    [ -f "$KEYCHAIN" ] && unlock && security find-identity -p codesigning "$KEYCHAIN" | grep -qF "\"$NAME\""
}

# Imports a .p12 into the keychain, made if needed, and lets codesign use it
# without asking.
import_p12() {
    local p12=$1
    if [ ! -f "$KEYCHAIN" ]; then
        security create-keychain -p "$PASSWORD" "$KEYCHAIN"
        # Never lock it by itself; it is unlocked before every build anyway.
        security set-keychain-settings "$KEYCHAIN"
    fi
    unlock
    security import "$p12" -k "$KEYCHAIN" -P "$P12_PASSWORD" -T /usr/bin/codesign >/dev/null
    security set-key-partition-list -S apple-tool:,apple: -s -k "$PASSWORD" "$KEYCHAIN" >/dev/null
    # codesign finds identities only in keychains on the user's search list.
    local listed
    listed=$(security list-keychains -d user | sed -e 's/^ *"//' -e 's/"$//')
    if ! grep -qxF "$KEYCHAIN" <<<"$listed"; then
        local keychains=()
        while IFS= read -r line; do [ -n "$line" ] && keychains+=("$line"); done <<<"$listed"
        security list-keychains -d user -s "${keychains[@]}" "$KEYCHAIN"
    fi
}

case "${1:-}" in
    --unlock)
        unlock
        exit 0
        ;;
    --export)
        file=${2:?usage: make-signing-cert.sh --export FILE}
        has_identity || { echo "There is no \"$NAME\" yet: run make signing-cert." >&2; exit 1; }
        security export -k "$KEYCHAIN" -t identities -f pkcs12 -P "$P12_PASSWORD" -o "$file"
        echo "Wrote \"$NAME\" to $file. Keep it somewhere safe, then delete it here."
        exit 0
        ;;
    --import)
        file=${2:?usage: make-signing-cert.sh --import FILE}
        has_identity && { echo "\"$NAME\" is already here."; exit 0; }
        import_p12 "$file"
        echo "Imported \"$NAME\" into $KEYCHAIN."
        exit 0
        ;;
    "") ;;
    *)
        echo "usage: make-signing-cert.sh [--unlock | --export FILE | --import FILE]" >&2
        exit 2
        ;;
esac

if has_identity; then
    echo "\"$NAME\" is already in $KEYCHAIN."
    exit 0
fi

work=$(mktemp -d)
trap 'rm -rf "${work:?}"' EXIT

cat > "$work/req.cnf" <<EOF
[req]
distinguished_name = name
x509_extensions = ext
prompt = no
[name]
CN = $NAME
[ext]
basicConstraints = critical,CA:false
keyUsage = critical,digitalSignature
extendedKeyUsage = critical,codeSigning
EOF

# Twenty years: codesign will not sign with an expired certificate, and a new
# one would mean asking for every permission again.
/usr/bin/openssl req -x509 -newkey rsa:2048 -nodes -days 7300 -config "$work/req.cnf" \
    -keyout "$work/key.pem" -out "$work/cert.pem" 2>/dev/null
# The system's LibreSSL writes a PKCS#12 that `security import` reads.
/usr/bin/openssl pkcs12 -export -name "$NAME" -inkey "$work/key.pem" -in "$work/cert.pem" \
    -out "$work/identity.p12" -passout "pass:$P12_PASSWORD"

import_p12 "$work/identity.p12"
echo "Made \"$NAME\" in $KEYCHAIN."
echo "Back it up with: scripts/make-signing-cert.sh --export ~/brooky-signing.p12"
