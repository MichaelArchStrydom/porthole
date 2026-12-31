#!/usr/bin/env bash
# Builds build/Porthole.exe with MinGW-w64 g++. Run it in Git Bash. It only links libraries that come with Windows.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build/obj

# winget puts WinLibs' g++ here without adding it to the PATH of windows that were already open
if W=$(ls -d "${LOCALAPPDATA:-}"/Microsoft/WinGet/Packages/BrechtSanders.WinLibs*/mingw64/bin 2>/dev/null | head -1) && [ -n "$W" ]; then
    PATH="$(cygpath -u "$W"):$PATH"
fi
if ! command -v g++ >/dev/null || ! g++ -dumpmachine | grep -q mingw; then
    echo "MinGW-w64's g++ is missing. Install it with:"
    echo "    winget install BrechtSanders.WinLibs.POSIX.UCRT"
    echo "then open a new Git Bash window and try again."
    exit 1
fi

FLAGS=(
    -std=c++20 -O2 -Wall -Wextra -Wno-unknown-pragmas -Wno-missing-field-initializers -Wno-misleading-indentation
    -D_WIN32_WINNT=0x0A00 -DNOMINMAX -DUNICODE -D_UNICODE
    -fstack-protector-strong -D_GLIBCXX_ASSERTIONS -D_FORTIFY_SOURCE=2 -ftrivial-auto-var-init=zero
)
LIBS=(
    -static
    -lmfplat -lmfuuid -lmf -lwmcodecdspuuid -lstrmiids
    -ld3d11 -ldxgi -ld3dcompiler_47 -ld2d1 -ldwrite -lgdiplus -lgdi32
    -ldwmapi -luxtheme -lcomctl32 -lshlwapi -lpropsys -lole32 -loleaut32 -luuid
    -lcrypt32 -lbcrypt -lws2_32 -lwtsapi32 -ldnsapi
)

newest_header=$(ls -t core/*.h viewer/*.h | head -1)
jobs=()
objects=()
for f in core/*.cpp viewer/*.cpp; do
    o=build/obj/$(basename "$f" .cpp).o
    objects+=("$o")
    if [ ! -f "$o" ] || [ "$newest_header" -nt "$o" ] || [ "$f" -nt "$o" ] || [ build.sh -nt "$o" ]; then
        g++ "${FLAGS[@]}" -c "$f" -o "$o" &
        jobs+=($!)
    fi
done
for j in "${jobs[@]:-}"; do [ -z "$j" ] || wait "$j"; done

if [ ${#jobs[@]} = 0 ] && [ build/Porthole.exe -nt viewer/porthole.rc ]; then
    echo "Built build/Porthole.exe (nothing changed)"
    exit
fi
windres -I viewer viewer/porthole.rc -O coff -o build/obj/rc.o
g++ -municode -mwindows -Wl,--dynamicbase,--nxcompat,--high-entropy-va -s "${objects[@]}" build/obj/rc.o \
    -o build/Porthole.exe "${LIBS[@]}"
echo "Built build/Porthole.exe"
