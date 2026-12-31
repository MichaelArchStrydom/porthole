#!/bin/bash
# Builds Porthole.app. Needs only Apple's command line tools (xcode-select --install).
#   ./build.sh              for this Mac
#   ./build.sh --universal  for both Apple silicon and Intel
set -euo pipefail
cd "$(dirname "$0")"
if [ "$(uname)" != Darwin ]; then echo "Run this on the Mac."; exit 1; fi
if ! xcode-select -p >/dev/null 2>&1; then
    echo "Apple's command line tools are missing. Run:  xcode-select --install"
    exit 1
fi
if [ "$(sw_vers -productVersion | cut -d. -f1)" -lt 14 ]; then echo "Porthole needs macOS 14 or newer."; exit 1; fi

APP=build/Porthole.app
BIN="$APP/Contents/MacOS/Porthole"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS"
cp Info.plist "$APP/Contents/Info.plist"

if [ "${1:-}" = --universal ]; then
    for arch in arm64 x86_64; do
        swiftc -O -swift-version 5 -target $arch-apple-macos14.0 Sources/*.swift -o "build/Porthole-$arch"
    done
    lipo -create build/Porthole-arm64 build/Porthole-x86_64 -output "$BIN"
    rm build/Porthole-arm64 build/Porthole-x86_64
else
    swiftc -O -swift-version 5 -target "$(uname -m)-apple-macos14.0" Sources/*.swift -o "$BIN"
fi
"$BIN" --selftest ../tests/noise_vectors.txt

# With a fixed signing identity macOS remembers the permissions you grant across rebuilds; without one it asks again
# after each rebuild.
ID=$(security find-identity -v -p codesigning 2>/dev/null | awk '/Apple Development|Developer ID Application/{print $2; exit}')
KEYS="$HOME/Library/Application Support/Porthole/signing"
if [ -z "$ID" ] && [ -e "$KEYS/porthole.keychain-db" ]; then  # made by make-signing-key.sh
    security unlock-keychain -p "$(cat "$KEYS/password")" "$KEYS/porthole.keychain-db"
    ID=$(security find-identity -p codesigning "$KEYS/porthole.keychain-db" | awk '/Porthole Local Signing/{print $2; exit}')
    codesign --force --options runtime --keychain "$KEYS/porthole.keychain-db" --sign "$ID" "$APP"
else
    codesign --force --options runtime --sign "${ID:--}" "$APP"
fi
echo
echo "Built $(pwd)/$APP"
echo "Drag it to Applications, then open it."
