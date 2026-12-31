#!/usr/bin/env bash
# Builds the test programs. Run ./build.sh first: the app's own compiled code is what gets tested.
set -euo pipefail
cd "$(dirname "$0")/.."
if W=$(ls -d "${LOCALAPPDATA:-}"/Microsoft/WinGet/Packages/BrechtSanders.WinLibs*/mingw64/bin 2>/dev/null | head -1) && [ -n "$W" ]; then
    PATH="$(cygpath -u "$W"):$PATH"
fi

O=build/obj
CORE="$O/channel.o $O/crypto.o $O/noise.o"
FLAGS=(
    -std=c++20 -O2 -Wall -Wextra -Wno-unknown-pragmas -Wno-missing-field-initializers -Wno-misleading-indentation
    -D_WIN32_WINNT=0x0A00 -DNOMINMAX -DUNICODE -D_UNICODE
)

jobs=()
# make <name> "<objects from the app>" "<libraries>"
make() {
    [ "build/$1.exe" -nt "tests/$1.cpp" ] && [ "build/$1.exe" -nt build/Porthole.exe ] && return
    g++ "${FLAGS[@]}" "tests/$1.cpp" $2 -o "build/$1.exe" -static $3 &
    jobs+=($!)
}
make fakemac "$CORE $O/icons.o" "-lmfplat -lmfuuid -lmf -lwmcodecdspuuid -lgdiplus -lgdi32 -lshlwapi -lole32 -loleaut32 -luuid -lbcrypt -lws2_32"
make unit_core "$CORE" "-lbcrypt -lws2_32"
make unit_clip "$O/clipboard.o $O/icons.o" "-lgdiplus -lgdi32 -lshlwapi -lole32 -luuid"
make unit_ui "$O/keymap.o" ""
make hook_check "" ""
make advertise "" "-ldnsapi -lws2_32"
make hostprobe "$CORE" "-lbcrypt -lws2_32"
for j in "${jobs[@]:-}"; do [ -z "$j" ] || wait "$j"; done
echo "tests built"
