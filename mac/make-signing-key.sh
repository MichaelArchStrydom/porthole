#!/bin/bash
# Makes a private signing key for this Mac only, so macOS keeps recognising Porthole after a rebuild and doesn't ask for the
# permissions again. It is not trusted by any other computer. Undo with:  ./make-signing-key.sh --remove
set -euo pipefail
NAME="Porthole Local Signing"; DIR="$HOME/Library/Application Support/Porthole/signing"; KC="$DIR/porthole.keychain-db"
if [ "${1:-}" = --remove ]; then security delete-keychain "$KC" 2>/dev/null || true; rm -f "$DIR/password"; rmdir "$DIR" 2>/dev/null || true; echo "Removed."; exit 0; fi
[ -e "$KC" ] && { echo "Already there."; exit 0; }
mkdir -p "$DIR"; chmod 700 "$DIR"; umask 077; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
openssl rand -hex 24 > "$DIR/password"; PW=$(cat "$DIR/password")
printf '[req]\ndistinguished_name=d\nx509_extensions=e\nprompt=no\n[d]\nCN=%s\n[e]\nbasicConstraints=critical,CA:false\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=critical,codeSigning\n' "$NAME" > "$T/c.cnf"
/usr/bin/openssl req -x509 -newkey rsa:2048 -nodes -days 7300 -config "$T/c.cnf" -keyout "$T/k.pem" -out "$T/c.pem" 2>/dev/null
/usr/bin/openssl pkcs12 -export -inkey "$T/k.pem" -in "$T/c.pem" -name "$NAME" -passout "pass:$PW" -out "$T/i.p12"
security create-keychain -p "$PW" "$KC"; security unlock-keychain -p "$PW" "$KC"
security import "$T/i.p12" -k "$KC" -P "$PW" -T /usr/bin/codesign >/dev/null
security set-key-partition-list -S apple-tool:,apple: -s -k "$PW" "$KC" >/dev/null
echo "Made the signing key \"$NAME\" in $DIR"
